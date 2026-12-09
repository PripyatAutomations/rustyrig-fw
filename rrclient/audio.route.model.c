// SPDX-License-Identifier: GPL-2.0-only
/* Shared PCM routing model. No server database or GTK dependencies.
 * The server owns live state; the client only validates/describes copies. */
#include <rrclient/audio.route.model.h>
#include <glib.h>
#include <stdint.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

bool rr_audio_route_compile_matrix(const rr_audio_route_state_t *state, rr_audio_route_matrix_t *out) {
   if (!state || !out || state->remote_gain_percent > 200 || state->serial_gain_percent > 200) {
      return false;
   }
   /* Transport PCM OUT -> auxiliary processor -> transport PCM IN would
    * close a feedback path through external workers. Require an explicit
    * feedback/delay primitive before permitting this topology. */
   if (state->aux_to_transport && state->talkback_to_serial) {
      return false;
   }
   *out = (rr_audio_route_matrix_t){0};
   out->enabled[RR_AUDIO_ROUTE_SOURCE_CAPTURE][RR_AUDIO_ROUTE_SINK_TRANSPORT] = state->remote_rx;
   out->enabled[RR_AUDIO_ROUTE_SOURCE_CAPTURE][RR_AUDIO_ROUTE_SINK_AUX_PCM] = state->serial_rx;
   out->enabled[RR_AUDIO_ROUTE_SOURCE_CAPTURE][RR_AUDIO_ROUTE_SINK_PLAYBACK] = state->capture_monitor;
   out->enabled[RR_AUDIO_ROUTE_SOURCE_TRANSPORT][RR_AUDIO_ROUTE_SINK_TRANSPORT] = state->talkback_to_codec;
   out->enabled[RR_AUDIO_ROUTE_SOURCE_TRANSPORT][RR_AUDIO_ROUTE_SINK_AUX_PCM] = state->talkback_to_serial;
   out->enabled[RR_AUDIO_ROUTE_SOURCE_TRANSPORT][RR_AUDIO_ROUTE_SINK_PLAYBACK] = state->tx_playback;
   out->enabled[RR_AUDIO_ROUTE_SOURCE_AUX_PCM][RR_AUDIO_ROUTE_SINK_TRANSPORT] = state->aux_to_transport;
   out->enabled[RR_AUDIO_ROUTE_SOURCE_AUX_PCM][RR_AUDIO_ROUTE_SINK_PLAYBACK] = state->aux_to_playback;
   out->gain[RR_AUDIO_ROUTE_SINK_TRANSPORT] = state->remote_gain_percent;
   out->gain[RR_AUDIO_ROUTE_SINK_AUX_PCM] = state->serial_gain_percent;
   out->gain[RR_AUDIO_ROUTE_SINK_PLAYBACK] = 100;
   return true;
}
bool rr_audio_route_matrix_connected(const rr_audio_route_matrix_t *plan, rr_audio_route_source_t from, rr_audio_route_sink_t to) {
   return plan && (unsigned)from < RR_AUDIO_ROUTE_SOURCE_COUNT && (unsigned)to < RR_AUDIO_ROUTE_SINK_COUNT && plan->enabled[from][to];
}
/* The gain blocks have a single input/output each. Rig RX can fan out to
 * both; input pins cannot accept arbitrary producer identities yet. */
static const rr_audio_route_port_descriptor_t ports[] = {
   {"rig.rx", "rig-capture", "OUT", "PCM", RR_AUDIO_ROUTE_PORT_PCM, true, 2, 0, false, 0, 0, 0, false},
   {"gain.remote", "gain", "IN", "PCM", RR_AUDIO_ROUTE_PORT_PCM, false, 1, 0, false, 0, 0, 0, false},
   {"gain.remote", "gain", "OUT", "PCM", RR_AUDIO_ROUTE_PORT_PCM, true, 1, 0, false, 0, 0, 0, false},
   {"gain.remote", "gain", "GAIN", "percent", RR_AUDIO_ROUTE_PORT_NUMBER, false, 1, 0, true, 0, 200, 0, true},
   {"gain.serial", "gain", "IN", "PCM", RR_AUDIO_ROUTE_PORT_PCM, false, 1, 0, false, 0, 0, 0, false},
   {"gain.serial", "gain", "OUT", "PCM", RR_AUDIO_ROUTE_PORT_PCM, true, 1, 0, false, 0, 0, 0, false},
   {"gain.serial", "gain", "GAIN", "percent", RR_AUDIO_ROUTE_PORT_NUMBER, false, 1, 0, true, 0, 200, 0, true},
   {"remote.rx", "encoder-output", "IN", "PCM", RR_AUDIO_ROUTE_PORT_PCM, false, 1, 0, false, 0, 0, 0, false},
   {"serial.rx", "decoder-input", "IN", "PCM", RR_AUDIO_ROUTE_PORT_PCM, false, 1, 0, false, 0, 0, 0, false}};
/* Rig descriptors are shared by server, client and future script bindings.
 * No server hardware state, PTT authority or GUI linkage is stored here. */
/* The fwdsp codec manager already owns negotiation and per-channel fan-out.
 * These endpoint pins are an inventory/control-plane view of that existing
 * execution path, not a second codec graph or a physical sound device. */
bool rr_audio_route_transport_id(const char *rig_uuid, char *out, size_t capacity) {
   if (!rig_uuid || !*rig_uuid || !out || !capacity || strchr(rig_uuid, '.')) {
      return false;
   }
   int n = g_snprintf(out, capacity, "%s.transport", rig_uuid);
   return n > 0 && (size_t)n < capacity;
}
bool rr_audio_route_pcm_endpoint_port(const char *block_id, unsigned sample_rate_hz, bool output, rr_audio_route_port_descriptor_t *out) {
   if (!block_id || !*block_id || !out || (sample_rate_hz != 16000 && sample_rate_hz != 44100 && sample_rate_hz != 48000)) {
      return false;
   }
   *out = (rr_audio_route_port_descriptor_t){.block_id = block_id,
                                             .kind = "audio-endpoint",
                                             .pin_id = output ? "PCM_OUT" : "PCM_IN",
                                             .unit = "PCM",
                                             .signal = RR_AUDIO_ROUTE_PORT_PCM,
                                             .output = output,
                                             .multiplicity = output ? RR_AUDIO_ROUTE_FANOUT_UNLIMITED : 1u,
                                             .rate_hz = sample_rate_hz};
   return true;
}
bool rr_audio_route_transport_port_at(const char *block_id, bool output, rr_audio_route_port_descriptor_t *out) {
   if (!block_id || !*block_id || !out) {
      return false;
   }
   if (!rr_audio_route_pcm_endpoint_port(block_id, 16000, output, out)) {
      return false;
   }
   out->kind = "fwdsp-transport";
   return true;
}
bool rr_audio_route_codec_id(const char *rig_uuid, bool encode, char *out, size_t capacity) {
   if (!rig_uuid || !*rig_uuid || !out || !capacity || strchr(rig_uuid, '.')) {
      return false;
   }
   int n = g_snprintf(out, capacity, "%s.%s.codec", rig_uuid, encode ? "tx" : "rx");
   return n > 0 && (size_t)n < capacity;
}
bool rr_audio_route_codec_port_at(const char *block_id, bool encode, rr_audio_route_port_descriptor_t *out) {
   if (!block_id || !*block_id || !out) {
      return false;
   }
   *out = (rr_audio_route_port_descriptor_t){.block_id = block_id,
                                             .kind = encode ? "codec-encoder-fanout" : "codec-decoder-fanin",
                                             .pin_id = encode ? "PCM_IN" : "PCM_OUT",
                                             .unit = "PCM",
                                             .signal = RR_AUDIO_ROUTE_PORT_PCM,
                                             .output = !encode,
                                             .multiplicity = encode ? 1u : RR_AUDIO_ROUTE_FANOUT_UNLIMITED,
                                             .rate_hz = 16000};
   return true;
}
bool rr_audio_route_device_id(const char *rig_uuid, bool capture, char *out, size_t capacity) {
   if (!rig_uuid || !*rig_uuid || !out || !capacity || strchr(rig_uuid, '.')) {
      return false;
   }
   int written = g_snprintf(out, capacity, "device.%s.%s", rig_uuid, capture ? "capture" : "playback");
   return written > 0 && (size_t)written < capacity;
}
bool rr_audio_route_device_port_at(const char *block_id, bool capture, unsigned rate_hz, rr_audio_route_port_descriptor_t *out) {
   if (!block_id || !*block_id || !out || (rate_hz && rate_hz != 44100 && rate_hz != 48000)) {
      return false;
   }
   *out = (rr_audio_route_port_descriptor_t){.block_id = block_id,
                                             .kind = capture ? "audio-device-capture" : "audio-device-playback",
                                             .pin_id = capture ? "PCM_OUT" : "PCM_IN",
                                             .unit = "PCM",
                                             .signal = RR_AUDIO_ROUTE_PORT_PCM,
                                             .output = capture,
                                             .multiplicity = capture ? RR_AUDIO_ROUTE_FANOUT_UNLIMITED : 1u,
                                             .rate_hz = rate_hz};
   return true;
}
unsigned rr_audio_route_rig_control_port_count(void) {
   return 6u;
}
unsigned rr_audio_route_rig_port_count(bool has_rx, bool has_tx) {
   return 6u + (has_rx ? 2u : 0u) + (has_tx ? 2u : 0u);
}
bool rr_audio_route_rig_port_at_rate(const char *rig_id, unsigned index, bool has_rx, bool has_tx, unsigned hq_rate, rr_audio_route_port_descriptor_t *out) {
   if (!rig_id || !*rig_id || !out) {
      return false;
   }
   static const rr_audio_route_port_descriptor_t capability[] = {
      {NULL, "rig", "PTT", "bool", RR_AUDIO_ROUTE_PORT_BOOLEAN, false, 1, 0, true, 0, 1, 0, false},
      {NULL, "rig", "COS", "bool", RR_AUDIO_ROUTE_PORT_BOOLEAN, true, 1, 0, true, 0, 1, 0, false},
      {NULL, "rig", "FREQ", "Hz", RR_AUDIO_ROUTE_PORT_NUMBER, false, 1, 0, true, 0, 6000000000., 0, false},
      {NULL, "rig", "MODE", "mode", RR_AUDIO_ROUTE_PORT_NUMBER, false, 1, 0, false, 0, 0, 0, false},
      /* Unlike FREQ (input to rig control), VFO_OUT observes the
       * receiver's tuned frequency and can drive independent SDR slices.
       * An output cable never grants authority to retune the source rig. */
      {NULL, "rig", "VFO_OUT", "Hz", RR_AUDIO_ROUTE_PORT_NUMBER, true, 1, 0, true, 0, 6000000000., 0, false},
      /* Read-only mode observation. It cannot write to the source rig. */
      {NULL, "rig", "MODE_OUT", "mode", RR_AUDIO_ROUTE_PORT_NUMBER, true, 1, 0, false, 0, 0, 0, false},
      {NULL, "rig", "RX_PCM", "PCM", RR_AUDIO_ROUTE_PORT_PCM, true, 1, 16000, false, 0, 0, 0, false},
      {NULL, "rig", "RX_HQ", "PCM", RR_AUDIO_ROUTE_PORT_PCM, true, 1, 0, false, 0, 0, 0, false},
      {NULL, "rig", "TX_PCM", "PCM", RR_AUDIO_ROUTE_PORT_PCM, false, 1, 16000, false, 0, 0, 0, false},
      {NULL, "rig", "TX_HQ", "PCM", RR_AUDIO_ROUTE_PORT_PCM, false, 1, 0, false, 0, 0, 0, false}};
   unsigned pick = index;
   if (index >= 6) {
      if (has_rx && index < 8) {
         pick = index;
      } else if (has_tx && index >= 6 + (has_rx ? 2u : 0u) && index < 8 + (has_rx ? 2u : 0u)) {
         pick = 8 + index - (6 + (has_rx ? 2u : 0u));
      } else {
         return false;
      }
   }
   if (pick >= G_N_ELEMENTS(capability)) {
      return false;
   }
   *out = capability[pick];
   if (pick == 7 || pick == 9) {
      if (hq_rate && hq_rate != 44100 && hq_rate != 48000) {
         return false;
      }
      out->rate_hz = hq_rate;
   }
   out->block_id = rig_id;
   return true;
}
bool rr_audio_route_rig_port_at(const char *rig_id, unsigned index, bool has_rx, bool has_tx, rr_audio_route_port_descriptor_t *out) {
   return rr_audio_route_rig_port_at_rate(rig_id, index, has_rx, has_tx, 0, out);
}
bool rr_audio_route_topology(const rr_audio_route_state_t *state, rr_audio_route_topology_t *out) {
   if (!state || !out || state->remote_gain_percent > 200 || state->serial_gain_percent > 200) {
      return false;
   }
   *out = (rr_audio_route_topology_t){.node_count = RR_AUDIO_ROUTE_MAX_NODES,
                                      .nodes = {{"rig.rx", "Rig RX capture", "rig-capture", true, false, 100},
                                                {"gain.remote", "Remote RX gain", "gain", false, false, state->remote_gain_percent},
                                                {"remote.rx", "Remote RX encoder", "encoder-output", false, true, 100},
                                                {"gain.serial", "Serial RX gain", "gain", false, false, state->serial_gain_percent},
                                                {"serial.rx", "Serial RX decoder", "decoder-input", false, true, 100}}};
   if (state->remote_rx) {
      out->edges[out->edge_count++] = (rr_audio_route_edge_t){0, 1};
      out->edges[out->edge_count++] = (rr_audio_route_edge_t){1, 2};
   }
   if (state->serial_rx) {
      out->edges[out->edge_count++] = (rr_audio_route_edge_t){0, 3};
      out->edges[out->edge_count++] = (rr_audio_route_edge_t){3, 4};
   }
   return true;
}
/* Compile executable RX sink paths from the same topology the
 * editor renders and rr_audio_graph validates. The first execution stage
 * supports an optional gain processor between rig RX and each sink. */
bool rr_audio_route_compile_execution(const rr_audio_route_state_t *state, rr_audio_route_execution_t *out) {
   if (!state || !out) {
      return false;
   }
   rr_audio_route_topology_t graph;
   if (!rr_audio_route_topology(state, &graph)) {
      return false;
   }
   rr_audio_route_execution_t result = {0};
   const char *sinks[] = {"remote.rx", "serial.rx"};
   for (unsigned sink = 0; sink < G_N_ELEMENTS(sinks); sink++) {
      unsigned sink_index = graph.node_count;
      for (unsigned i = 0; i < graph.node_count; i++) {
         if (!strcmp(graph.nodes[i].id, sinks[sink])) {
            sink_index = i;
            break;
         }
      }
      if (sink_index == graph.node_count) {
         return false;
      }
      for (unsigned e = 0; e < graph.edge_count; e++) {
         if (graph.edges[e].dst != sink_index) {
            continue;
         }
         unsigned gain_index = graph.edges[e].src;
         if (gain_index >= graph.node_count || strcmp(graph.nodes[gain_index].kind, "gain")) {
            return false;
         }
         bool fed = false;
         for (unsigned j = 0; j < graph.edge_count; j++) {
            if (graph.edges[j].src == 0 && graph.edges[j].dst == gain_index) {
               fed = true;
               break;
            }
         }
         if (!fed) {
            return false;
         }
         if (sink == 0) {
            result.remote_rx = true;
            result.remote_gain_percent = graph.nodes[gain_index].gain_percent;
         } else {
            result.serial_rx = true;
            result.serial_gain_percent = graph.nodes[gain_index].gain_percent;
         }
      }
   }
   /* Preserve gain settings on disconnected branches for later reconnection. */
   if (!result.remote_rx) {
      result.remote_gain_percent = state->remote_gain_percent;
   }
   if (!result.serial_rx) {
      result.serial_gain_percent = state->serial_gain_percent;
   }
   *out = result;
   return true;
}
rr_audio_graph_t *rr_audio_route_fabric_create_rate(const rr_audio_route_state_t *state, unsigned hq_rate) {
   rr_audio_route_matrix_t routes;
   if (!rr_audio_route_compile_matrix(state, &routes) || (hq_rate != 44100 && hq_rate != 48000)) {
      return NULL;
   }
   /* Native HQ capture never needs a 16->HQ->16 loop. Transport
    * and auxiliary processors each expose independent PCM input/output
    * endpoints; no signal is implicitly fed back through a processor.
    * The auxiliary output is a normal 16k source, initially disconnected,
    * until a producer is explicitly routed and authorized. */
   typedef struct {
      const char *name;
      rr_ag_node_type_t type;
      unsigned input, output;
   } node_def_t;
   const node_def_t nodes[] = {{"capture.hq", RR_AG_SOURCE, 0, hq_rate},       {"capture.16", RR_AG_SOURCE, 0, 16000},
                               {"transport.pcm.out", RR_AG_SOURCE, 0, 16000},  {"capture.src.16", RR_AG_PROCESSOR, hq_rate, 16000},
                               {"playback.mix.16", RR_AG_MIXER, 16000, 16000}, {"playback.src.hq", RR_AG_PROCESSOR, 16000, hq_rate},
                               {"transport.pcm.in", RR_AG_SINK, 16000, 0},     {"aux.pcm.in", RR_AG_SINK, 16000, 0},
                               {"aux.pcm.out", RR_AG_SOURCE, 0, 16000},        {"playback.pcm.in", RR_AG_SINK, hq_rate, 0}};
   rr_audio_graph_t *graph = rr_audio_graph_new();
   if (!graph) {
      return NULL;
   }
   bool valid = true;
   for (unsigned i = 0; i < G_N_ELEMENTS(nodes) && valid; i++) {
      valid =
         rr_audio_graph_add_node(graph, nodes[i].name, nodes[i].type) && rr_audio_graph_set_pcm_rates(graph, nodes[i].name, nodes[i].input, nodes[i].output);
      if (valid && nodes[i].type == RR_AG_SINK) {
         valid = rr_audio_graph_set_input_policy(graph, nodes[i].name, RR_AG_INPUT_MIX);
      }
   }
#define ROUTE_EDGE(src, dst)                                                                                                                                   \
   do {                                                                                                                                                        \
      if (valid) {                                                                                                                                             \
         valid = rr_audio_graph_add_link(graph, (src), (dst), RR_AG_NORMAL);                                                                                   \
      }                                                                                                                                                        \
   } while (0)
   if (valid && state->capture_to_rx) {
      /* No path through both converters: native HQ reaches PCM sinks only
       * through capture.src.16 and never reaches playback.src.hq. */
      if (state->remote_rx || state->serial_rx) {
         ROUTE_EDGE("capture.hq", "capture.src.16");
      }
      if (state->remote_rx) {
         ROUTE_EDGE("capture.src.16", "transport.pcm.in");
         ROUTE_EDGE("capture.16", "transport.pcm.in");
      }
      if (state->serial_rx) {
         ROUTE_EDGE("capture.src.16", "aux.pcm.in");
         ROUTE_EDGE("capture.16", "aux.pcm.in");
      }
      if (state->capture_monitor) {
         ROUTE_EDGE("capture.hq", "playback.pcm.in");
         ROUTE_EDGE("capture.16", "playback.mix.16");
      }
   }
   if (routes.enabled[RR_AUDIO_ROUTE_SOURCE_TRANSPORT][RR_AUDIO_ROUTE_SINK_TRANSPORT]) {
      ROUTE_EDGE("transport.pcm.out", "transport.pcm.in");
   }
   if (routes.enabled[RR_AUDIO_ROUTE_SOURCE_AUX_PCM][RR_AUDIO_ROUTE_SINK_TRANSPORT]) {
      ROUTE_EDGE("aux.pcm.out", "transport.pcm.in");
   }
   if (routes.enabled[RR_AUDIO_ROUTE_SOURCE_AUX_PCM][RR_AUDIO_ROUTE_SINK_PLAYBACK]) {
      ROUTE_EDGE("aux.pcm.out", "playback.mix.16");
   }
   if (routes.enabled[RR_AUDIO_ROUTE_SOURCE_TRANSPORT][RR_AUDIO_ROUTE_SINK_AUX_PCM]) {
      ROUTE_EDGE("transport.pcm.out", "aux.pcm.in");
   }
   if (routes.enabled[RR_AUDIO_ROUTE_SOURCE_TRANSPORT][RR_AUDIO_ROUTE_SINK_PLAYBACK]) {
      ROUTE_EDGE("transport.pcm.out", "playback.mix.16");
   }
   if (valid && ((state->capture_to_rx && state->capture_monitor) || state->tx_playback || state->aux_to_playback)) {
      ROUTE_EDGE("playback.mix.16", "playback.src.hq");
      ROUTE_EDGE("playback.src.hq", "playback.pcm.in");
   }
#undef ROUTE_EDGE
   if (!valid) {
      rr_audio_graph_free(graph);
      return NULL;
   }
   return graph;
}
rr_audio_graph_t *rr_audio_route_fabric_create(const rr_audio_route_state_t *state) {
   return rr_audio_route_fabric_create_rate(state, 48000);
}
/* Shared headless topology for the entire server document. A separate
 * fabric is only a temporary validated template; it is copied into one
 * host graph with stable rig UUID namespaces before it is destroyed.
 * Pages and trunk presentation never alter the PCM executor topology. */
rr_audio_graph_t *rr_audio_route_document_pcm_graph(const rr_audio_route_document_t *doc, unsigned hq_rate) {
   if (!doc || doc->rig_count > RR_AUDIO_ROUTE_MAX_RIGS ||
       (hq_rate != 44100 && hq_rate != 48000))
      return NULL;
   rr_audio_graph_t *combined = rr_audio_graph_new();
   if (!combined)
      return NULL;
   rr_audio_graph_snapshot_t *template = g_new0(rr_audio_graph_snapshot_t, 1);
   bool ok = template != NULL;
   for (unsigned i = 0; ok && i < doc->rig_count; i++) {
      const rr_audio_route_rig_t *rig = &doc->rigs[i];
      rr_audio_graph_t *part = rr_audio_route_fabric_create_rate(&rig->state, hq_rate);
      ok = part && rr_audio_graph_snapshot(part, template) &&
           rr_audio_graph_append_pcm_snapshot(combined, template, rig->uuid);
      rr_audio_graph_free(part);
   }
   g_free(template);
   if (!ok) {
      rr_audio_graph_free(combined);
      return NULL;
   }
   return combined;
}
rr_audio_graph_t *rr_audio_route_graph_create(const rr_audio_route_state_t *state) {
   rr_audio_route_topology_t topology;
   if (!rr_audio_route_topology(state, &topology)) {
      return NULL;
   }
   rr_audio_graph_t *graph = rr_audio_graph_new();
   if (!graph) {
      return NULL;
   }
   for (unsigned i = 0; i < topology.node_count; i++) {
      rr_ag_node_type_t type = topology.nodes[i].source ? RR_AG_SOURCE : topology.nodes[i].sink ? RR_AG_SINK : RR_AG_PROCESSOR;
      if (!rr_audio_graph_add_node(graph, topology.nodes[i].id, type) ||
          !rr_audio_graph_set_pcm_rates(graph, topology.nodes[i].id, type == RR_AG_SOURCE ? 0u : 16000u, type == RR_AG_SINK ? 0u : 16000u)) {
         rr_audio_graph_free(graph);
         return NULL;
      }
   }
   for (unsigned i = 0; i < topology.edge_count; i++) {
      const rr_audio_route_edge_t *edge = &topology.edges[i];
      if (edge->src >= topology.node_count || edge->dst >= topology.node_count ||
          !rr_audio_graph_add_channel_link(graph, topology.nodes[edge->src].id, topology.nodes[edge->dst].id, RR_AG_NORMAL, RR_AG_CHANNEL_LEFT)) {
         rr_audio_graph_free(graph);
         return NULL;
      }
   }
   return graph;
}
unsigned rr_audio_route_port_count(void) {
   return (unsigned)G_N_ELEMENTS(ports);
}
bool rr_audio_route_port_at(unsigned index, const rr_audio_route_state_t *state, rr_audio_route_port_descriptor_t *out) {
   if (!state || !out || index >= G_N_ELEMENTS(ports)) {
      return false;
   }
   *out = ports[index];
   if (!strcmp(out->block_id, "gain.remote") && !strcmp(out->pin_id, "GAIN")) {
      out->current = state->remote_gain_percent;
   } else if (!strcmp(out->block_id, "gain.serial") && !strcmp(out->pin_id, "GAIN")) {
      out->current = state->serial_gain_percent;
   }
   return true;
}
static const char initial[] = "[audio-routing]\n"
                              "version=6\n"
                              "rig_rx_remote_rx=true\n"
                              "rig_rx_serial_rx=true\n"
                              "capture_to_rx=true\n"
                              "tx_playback=true\n"
                              "playback_to_device=true\n"
                              "modem_input_enabled=true\n"
                              "ptt_control_enabled=true\n"
                              "talkback_to_codec=true\n"
                              "talkback_to_serial=false\n"
                              "capture_monitor=false\n"
                              "aux_to_transport=false\n"
                              "aux_to_playback=false\n"
                              "remote_gain_percent=100\n"
                              "serial_gain_percent=100\n";

const char *rr_audio_route_default(void) {
   return initial;
}

/* Identical device-list semantics for GTK client and headless server.
 * Only identifiers are collected here: no endpoint is opened by selection.
 * Each direction owns its own namespace; duplicate names are collapsed. */
GPtrArray *rr_audio_route_devices_collect(const char *captures, const char *playbacks, const char *primary_capture, const char *primary_playback) {
   GPtrArray *items = g_ptr_array_new_with_free_func(g_free);
   GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   const char *lists[] = {captures, playbacks};
   const char *primary[] = {primary_capture, primary_playback};
   for (guint direction = 0; direction < G_N_ELEMENTS(lists); direction++) {
      if (!lists[direction] || !*lists[direction]) {
         continue;
      }
      gchar **names = g_strsplit(lists[direction], ";", -1);
      for (guint i = 0; names[i]; i++) {
         gchar *name = g_strstrip(names[i]);
         if (!*name || !strcmp(name, "none") || (!direction && !strcmp(name, "default")) || (direction && g_str_has_prefix(name, "src."))) {
            continue;
         }
         if (!g_utf8_validate(name, -1, NULL) || strlen(name) > 255) {
            continue;
         }
         gchar *key = g_strdup_printf("%u:%s", direction, name);
         if (g_hash_table_contains(seen, key)) {
            g_free(key);
            continue;
         }
         g_hash_table_add(seen, key);
         rr_audio_route_device_selection_t *ep = g_malloc0(sizeof(*ep) + strlen(name) + 1);
         ep->name = (char *)(ep + 1);
         memcpy(ep->name, name, strlen(name) + 1);
         ep->capture = direction == 0;
         ep->primary = primary[direction] && !strcmp(primary[direction], name);
         g_ptr_array_add(items, ep);
      }
      g_strfreev(names);
   }
   g_hash_table_unref(seen);
   return items;
}
char *rr_audio_route_card_profile_key(const char *card_name) {
   if (!card_name || !*card_name) {
      return NULL;
   }
   char *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, card_name, -1);
   if (!digest) {
      return NULL;
   }
   char *key = g_strdup_printf("audio.card-profile.%.24s", digest);
   g_free(digest);
   return key;
}
static bool document_uuid_valid(const char *uuid) {
   if (!uuid || strlen(uuid) != 36) {
      return false;
   }
   for (unsigned i = 0; i < 36; i++) {
      if (i == 8 || i == 13 || i == 18 || i == 23) {
         if (uuid[i] != '-') {
            return false;
         }
      } else if (!g_ascii_isxdigit(uuid[i])) {
         return false;
      }
   }
   return true;
}
void rr_audio_route_document_init(rr_audio_route_document_t *doc) {
   if (!doc) {
      return;
   }
   memset(doc, 0, sizeof(*doc));
   doc->page_count = 1;
   doc->next_page_id = 2;
   doc->pages[0].id = 1;
   doc->defaults = (rr_audio_route_state_t){.remote_rx = true,
                                            .serial_rx = true,
                                            .remote_gain_percent = 100,
                                            .serial_gain_percent = 100,
                                            .capture_to_rx = true,
                                            .tx_playback = true,
                                            .playback_to_device = true,
                                            .modem_input_enabled = true,
                                            .ptt_control_enabled = true,
                                            .talkback_to_codec = true};
}
static bool document_page_text_valid(const char *s, size_t capacity) {
   if (!s || strlen(s) >= capacity || !g_utf8_validate(s, -1, NULL)) {
      return false;
   }
   for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
      if (*p < 32 || *p == 127) {
         return false;
      }
   }
   return true;
}
bool rr_audio_route_page_valid(const rr_audio_route_document_t *doc, unsigned id) {
   if (!doc || !id) {
      return false;
   }
   for (unsigned i = 0; i < doc->page_count; i++) {
      if (doc->pages[i].id == id) {
         return true;
      }
   }
   return false;
}
bool rr_audio_route_page_add(rr_audio_route_document_t *doc, const char *title, const char *description, unsigned *id) {
   if (!doc || doc->page_count >= RR_AUDIO_ROUTE_MAX_PAGES || !doc->next_page_id || !document_page_text_valid(title, 80) ||
       !document_page_text_valid(description, 256)) {
      return false;
   }
   rr_audio_route_page_t *page = &doc->pages[doc->page_count++];
   *page = (rr_audio_route_page_t){.id = doc->next_page_id++};
   g_strlcpy(page->title, title, sizeof(page->title));
   g_strlcpy(page->description, description, sizeof(page->description));
   if (id) {
      *id = page->id;
   }
   return true;
}
bool rr_audio_route_page_update(rr_audio_route_document_t *doc, unsigned id, const char *title, const char *description) {
   if (!doc || !document_page_text_valid(title, 80) || !document_page_text_valid(description, 256)) {
      return false;
   }
   for (unsigned i = 0; i < doc->page_count; i++) {
      if (doc->pages[i].id == id) {
         g_strlcpy(doc->pages[i].title, title, sizeof(doc->pages[i].title));
         g_strlcpy(doc->pages[i].description, description, sizeof(doc->pages[i].description));
         return true;
      }
   }
   return false;
}
/* Resolve the one independent sound-card block represented by a page
 * placement. A duplicate/ambiguous identity must fail closed. */
static int page_soundcard_index(const rr_audio_route_document_t *doc, const char *block_id) {
   int found = -1;
   for (unsigned i = 0; i < doc->capture_count; i++) {
      const rr_audio_route_capture_node_t *card = &doc->captures[i];
      const rr_audio_route_sink_node_t *sink = card->sink_ref &&
         card->sink_ref <= doc->sink_count ? &doc->sinks[card->sink_ref - 1] : NULL;
      char id[320];
      if (card->virtual_slot)
         g_snprintf(id, sizeof(id), "virtual:rrserver-dsp%u", card->virtual_slot - 1u);
      else
         g_snprintf(id, sizeof(id), "soundcard:%s",
                    card->name[0] ? card->name : sink ? sink->name : "unavailable");
      if (!strcmp(id, block_id)) {
         if (found >= 0) return -1; /* ambiguous */
         found = (int)i;
      }
   }
   return found;
}
/* Delete a standalone card and remove its explicit audio connections.
 * This operates only on a private document candidate, never on the server. */
static void page_soundcard_drop(rr_audio_route_document_t *doc, unsigned index) {
   const unsigned sink_ref = doc->captures[index].sink_ref;
   for (unsigned e = 0; e < doc->capture_edge_count;) {
      rr_audio_route_capture_edge_t *edge = &doc->capture_edges[e];
      if (edge->capture_index == index) {
         memmove(edge, edge + 1,
                 (--doc->capture_edge_count - e) * sizeof(*edge));
         continue;
      }
      if (edge->capture_index > index) edge->capture_index--;
      e++;
   }
   memmove(&doc->captures[index], &doc->captures[index + 1],
           (doc->capture_count - index - 1) * sizeof(doc->captures[0]));
   doc->capture_count--;
   if (!sink_ref) return;
   const unsigned sink_index = sink_ref - 1u;
   for (unsigned e = 0; e < doc->sink_edge_count;) {
      rr_audio_route_sink_edge_t *edge = &doc->sink_edges[e];
      if (edge->sink_index == sink_index) {
         memmove(edge, edge + 1,
                 (--doc->sink_edge_count - e) * sizeof(*edge));
         continue;
      }
      if (edge->sink_index > sink_index) edge->sink_index--;
      e++;
   }
   memmove(&doc->sinks[sink_index], &doc->sinks[sink_index + 1],
           (doc->sink_count - sink_index - 1) * sizeof(doc->sinks[0]));
   doc->sink_count--;
   for (unsigned i = 0; i < doc->capture_count; i++) {
      unsigned *ref = &doc->captures[i].sink_ref;
      if (*ref == sink_ref) *ref = 0;
      else if (*ref > sink_ref) (*ref)--;
   }
}
/* Only an empty page may be deleted by default. Explicit destructive
 * deletion is limited to independent sound-card blocks and trunk pairs
 * wholly within the page. Rig-owned CAT/PTT/VFO, modems, SDR workers,
 * and cross-page trunk peers must first be moved/removed individually. */
bool rr_audio_route_page_remove(rr_audio_route_document_t *doc, unsigned id, bool delete_blocks) {
   if (!doc || id == 1 || !rr_audio_route_page_valid(doc, id)) return false;
   rr_audio_route_document_t *candidate = g_memdup2(doc, sizeof(*doc));
   if (!candidate) return false;
   bool ok = true;
   for (unsigned i = 0; ok && i < candidate->page_block_count; i++) {
      const rr_audio_route_page_block_t *placement = &candidate->page_blocks[i];
      if (placement->page_id != id) continue;
      const int card_index = delete_blocks ?
         page_soundcard_index(candidate, placement->block_id) : -1;
      if (card_index < 0) { ok = false; break; }
      /* A playback sink shared with another card is not exclusively
       * owned by this page. Never erase another card's audio resource. */
      const unsigned sink_ref = candidate->captures[card_index].sink_ref;
      for (unsigned j = 0; sink_ref && j < candidate->capture_count; j++)
         if (j != (unsigned)card_index &&
             candidate->captures[j].sink_ref == sink_ref) ok = false;
   }
   for (unsigned i = 0; ok && i < candidate->trunk_count; i++) {
      const rr_audio_route_trunk_t *trunk = &candidate->trunks[i];
      if ((trunk->page[0] == id || trunk->page[1] == id) &&
          (!delete_blocks || trunk->page[0] != id || trunk->page[1] != id))
         ok = false;
   }
   /* Delete referenced standalone cards in descending index order, so
    * sink/capture indices and the physical cabling stay consistent. */
   if (ok && delete_blocks) {
      for (unsigned i = candidate->capture_count; i > 0; i--) {
         const rr_audio_route_capture_node_t *card = &candidate->captures[i - 1];
         const rr_audio_route_sink_node_t *sink = card->sink_ref &&
            card->sink_ref <= candidate->sink_count ?
            &candidate->sinks[card->sink_ref - 1] : NULL;
         char block_id[320];
         if (card->virtual_slot)
            g_snprintf(block_id,sizeof(block_id),"virtual:rrserver-dsp%u",card->virtual_slot - 1u);
         else
            g_snprintf(block_id,sizeof(block_id),"soundcard:%s",
                       card->name[0] ? card->name : sink ? sink->name : "unavailable");
         for (unsigned p = 0; p < candidate->page_block_count; p++)
            if (candidate->page_blocks[p].page_id == id &&
                !strcmp(candidate->page_blocks[p].block_id, block_id)) {
               page_soundcard_drop(candidate,i - 1);
               break;
            }
      }
      for (unsigned i = 0; i < candidate->trunk_count;) {
         if (candidate->trunks[i].page[0] == id && candidate->trunks[i].page[1] == id) {
            memmove(&candidate->trunks[i],&candidate->trunks[i + 1],
                    (--candidate->trunk_count - i) * sizeof(candidate->trunks[0]));
            continue;
         }
         i++;
      }
   }
   if (ok) {
      for (unsigned i = 0; i < candidate->page_block_count;) {
         if (candidate->page_blocks[i].page_id == id) {
            memmove(&candidate->page_blocks[i],&candidate->page_blocks[i + 1],
                    (--candidate->page_block_count - i) * sizeof(candidate->page_blocks[0]));
            continue;
         }
         i++;
      }
      for (unsigned i = 0; i < candidate->page_count; i++) {
         if (candidate->pages[i].id != id) continue;
         memmove(&candidate->pages[i],&candidate->pages[i + 1],
                 (--candidate->page_count - i) * sizeof(candidate->pages[0]));
         break;
      }
      char *snapshot = rr_audio_route_document_format(candidate);
      rr_audio_route_document_t *verified = g_new0(rr_audio_route_document_t, 1);
      ok = snapshot && verified &&
           rr_audio_route_document_parse(snapshot, verified, NULL, 0);
      g_free(verified);
      g_free(snapshot);
   }
   if (ok) *doc = *candidate;
   g_free(candidate);
   return ok;
}
unsigned rr_audio_route_page_of(const rr_audio_route_document_t *doc, const char *block_id) {
   if (!doc || !block_id) {
      return 1;
   }
   for (unsigned i = 0; i < doc->page_block_count; i++) {
      if (!strcmp(doc->page_blocks[i].block_id, block_id)) {
         return doc->page_blocks[i].page_id;
      }
   }
   return 1;
}
bool rr_audio_route_page_move(rr_audio_route_document_t *doc, const char *block_id, unsigned page) {
   if (!doc || !block_id || !*block_id || strlen(block_id) >= 128 || !rr_audio_route_page_valid(doc, page)) {
      return false;
   }
   for (unsigned i = 0; i < doc->page_block_count; i++) {
      if (!strcmp(doc->page_blocks[i].block_id, block_id)) {
         doc->page_blocks[i].page_id = page;
         return true;
      }
   }
   if (page == 1) {
      return true;
   }
   if (doc->page_block_count >= RR_AUDIO_ROUTE_MAX_PAGE_BLOCKS) {
      return false;
   }
   rr_audio_route_page_block_t *placement = &doc->page_blocks[doc->page_block_count++];
   g_strlcpy(placement->block_id, block_id, sizeof(placement->block_id));
   placement->page_id = page;
   return true;
}
bool rr_audio_route_trunk_add(rr_audio_route_document_t *doc, unsigned page, double x, double y, unsigned *index) {
   if (!doc || !rr_audio_route_page_valid(doc, page) || doc->trunk_count >= RR_AUDIO_ROUTE_MAX_TRUNKS || !isfinite(x) || !isfinite(y) || x < 0 || y < 0 ||
       x > 99000 || y > 99000) {
      return false;
   }
   unsigned serial = 1;
   bool collision;
   char id[64];
   do {
      collision = false;
      g_snprintf(id, sizeof(id), "trunk.%u", serial++);
      for (unsigned i = 0; i < doc->trunk_count; i++) {
         if (!strcmp(doc->trunks[i].id, id)) {
            collision = true;
         }
      }
   } while (collision && serial < RR_AUDIO_ROUTE_MAX_TRUNKS * 4u);
   if (collision) {
      return false;
   }
   rr_audio_route_trunk_t *t = &doc->trunks[doc->trunk_count];
   *t = (rr_audio_route_trunk_t){0};
   g_strlcpy(t->id, id, sizeof(t->id));
   t->page[0] = t->page[1] = page;
   t->x[0] = x;
   t->y[0] = y;
   t->x[1] = x + 240.;
   t->y[1] = y;
   if (index) {
      *index = doc->trunk_count;
   }
   doc->trunk_count++;
   return true;
}
static bool audio_trunk_label_valid(const char *label) {
   if (!label || !g_utf8_validate(label, -1, NULL) || strlen(label) >= sizeof(((rr_audio_route_trunk_t *)0)->label))
      return false;
   for (const unsigned char *p = (const unsigned char *)label; *p; ++p)
      if (*p < 32 || *p == 127) return false;
   return true;
}
bool rr_audio_route_trunk_set_label(rr_audio_route_document_t *doc, unsigned index, const char *label) {
   if (!doc || index >= doc->trunk_count || !audio_trunk_label_valid(label)) return false;
   g_strlcpy(doc->trunks[index].label, label, sizeof(doc->trunks[index].label));
   return true;
}
bool rr_audio_route_trunk_move(rr_audio_route_document_t *doc, unsigned index, unsigned end, unsigned page) {
   if (!doc || index >= doc->trunk_count || end > 1 || !rr_audio_route_page_valid(doc, page)) {
      return false;
   }
   rr_audio_route_trunk_t *t = &doc->trunks[index];
   /* Existing local wires must stay on their page. */
   for (unsigned i = 0; i < t->circuits; i++) {
      const rr_audio_route_trunk_circuit_t *ch = &t->channel[i];
      if (ch->source[0] && ((ch->direction == 1 ? 0u : 1u) == end) && rr_audio_route_page_of(doc, ch->source) != page) {
         return false;
      }
      if (ch->destination[0] && ((ch->direction == 1 ? 1u : 0u) == end) && rr_audio_route_page_of(doc, ch->destination) != page) {
         return false;
      }
   }
   t->page[end] = page;
   return true;
}
bool rr_audio_route_trunk_remove(rr_audio_route_document_t *doc, unsigned index) {
   if (!doc || index >= doc->trunk_count) {
      return false;
   }
   /* The caller must disconnect executing routes before destroying a pair. */
   for (unsigned i = 0; i < doc->trunks[index].circuits; i++) {
      if (doc->trunks[index].channel[i].source[0] && doc->trunks[index].channel[i].destination[0]) {
         return false;
      }
   }
   unsigned remain = --doc->trunk_count - index;
   memmove(&doc->trunks[index], &doc->trunks[index + 1], remain * sizeof(doc->trunks[0]));
   memset(&doc->trunks[doc->trunk_count], 0, sizeof(doc->trunks[0]));
   return true;
}
static bool rig_owns_block(const char *id, const char *alias) {
   if (!id || !alias || !*alias) {
      return false;
   }
   const size_t len = strlen(alias);
   return !strncmp(id, alias, len) && id[len] == '.';
}
bool rr_audio_route_document_remove_rig(rr_audio_route_document_t *doc,
                                        const char *uuid, const char *alias) {
   if (!doc || !uuid || !*uuid || !alias || !*alias) {
      return false;
   }
   rr_audio_route_document_t *next = g_memdup2(doc, sizeof(*doc));
   if (!next) {
      return false;
   }
   bool found = false;
   for (unsigned i = 0; i < next->rig_count;) {
      if (g_ascii_strcasecmp(next->rigs[i].uuid, uuid)) {
         i++;
         continue;
      }
      memmove(&next->rigs[i], &next->rigs[i + 1],
              (--next->rig_count - i) * sizeof(next->rigs[0]));
      memset(&next->rigs[next->rig_count], 0, sizeof(next->rigs[0]));
      found = true;
   }
   if (!found) {
      g_free(next);
      return false;
   }
   for (unsigned i = 0; i < next->rig_count; i++) {
      rr_audio_route_rig_t *rig = &next->rigs[i];
      if (!g_ascii_strcasecmp(rig->frequency_source_rig, uuid)) {
         rig->frequency_source_rig[0] = 0;
      }
      if (!g_ascii_strcasecmp(rig->mode_source_rig, uuid)) {
         rig->mode_source_rig[0] = 0;
      }
   }
   for (unsigned i = 0; i < next->sdr_count; i++) {
      rr_audio_route_sdr_t *slice = &next->sdrs[i];
      if (!g_ascii_strcasecmp(slice->frequency_source_rig, uuid)) {
         slice->frequency_source_rig[0] = 0;
      }
      if (!g_ascii_strcasecmp(slice->mode_source_rig, uuid)) {
         slice->mode_source_rig[0] = 0;
      }
   }
   for (unsigned i = 0; i < next->modem_count;) {
      if (g_ascii_strcasecmp(next->modems[i].rig_uuid, uuid)) {
         i++;
         continue;
      }
      memmove(&next->modems[i], &next->modems[i + 1],
              (--next->modem_count - i) * sizeof(next->modems[0]));
      memset(&next->modems[next->modem_count], 0, sizeof(next->modems[0]));
   }
   for (unsigned i = 0; i < next->sink_edge_count;) {
      if (g_ascii_strcasecmp(next->sink_edges[i].rig_uuid, uuid)) {
         i++;
         continue;
      }
      memmove(&next->sink_edges[i], &next->sink_edges[i + 1],
              (--next->sink_edge_count - i) * sizeof(next->sink_edges[0]));
   }
   for (unsigned i = 0; i < next->capture_edge_count;) {
      if (g_ascii_strcasecmp(next->capture_edges[i].rig_uuid, uuid)) {
         i++;
         continue;
      }
      memmove(&next->capture_edges[i], &next->capture_edges[i + 1],
              (--next->capture_edge_count - i) * sizeof(next->capture_edges[0]));
   }
   for (unsigned i = 0; i < next->page_block_count;) {
      if (!rig_owns_block(next->page_blocks[i].block_id, alias)) {
         i++;
         continue;
      }
      memmove(&next->page_blocks[i], &next->page_blocks[i + 1],
              (--next->page_block_count - i) * sizeof(next->page_blocks[0]));
   }
   /* Trunk pairs may be shared by several rigs. Disconnect only circuits
    * ending on this rig, leaving the trunk and other circuits intact. */
   for (unsigned i = 0; i < next->trunk_count; i++) {
      rr_audio_route_trunk_t *trunk = &next->trunks[i];
      for (unsigned j = 0; j < trunk->circuits; j++) {
         rr_audio_route_trunk_circuit_t *wire = &trunk->channel[j];
         /* Preserve typed pin identity and any unrelated peer endpoint. */
         if (rig_owns_block(wire->source, alias))
            wire->source[0] = 0;
         if (rig_owns_block(wire->destination, alias))
            wire->destination[0] = 0;
      }
   }
   char *encoded = rr_audio_route_document_format(next);
   bool valid = encoded != NULL;
   g_free(encoded);
   if (valid) {
      *doc = *next;
   }
   g_free(next);
   return valid;
}
rr_audio_route_rig_t *rr_audio_route_document_ensure(rr_audio_route_document_t *doc, const char *rig_uuid) {
   if (!doc || !document_uuid_valid(rig_uuid) || doc->rig_count > RR_AUDIO_ROUTE_MAX_RIGS) {
      return NULL;
   }
   for (unsigned i = 0; i < doc->rig_count; i++) {
      if (!g_ascii_strcasecmp(doc->rigs[i].uuid, rig_uuid)) {
         return &doc->rigs[i];
      }
   }
   if (doc->rig_count == RR_AUDIO_ROUTE_MAX_RIGS) {
      return NULL;
   }
   rr_audio_route_rig_t *rig = &doc->rigs[doc->rig_count++];
   memset(rig, 0, sizeof(*rig));
   g_strlcpy(rig->uuid, rig_uuid, sizeof(rig->uuid));
   rig->state = doc->defaults;
   return rig;
}
/* A new rig joins the existing routing page by default; users may move
 * its connected blocks to another page later. These are the same 15
 * stable slot names as the SrvRouting editor; slots 1 and 13 are legacy hidden device connectors.
 * The initial *signal* routes come from the document defaults and remain
 * independent of every other rig. Physical soundcard ports are never
 * auto-connected merely because a backend was added. */
bool rr_audio_route_document_provision_rig(rr_audio_route_document_t *doc, const char *rig_uuid, const char *alias, unsigned *page_id) {
   if (!doc || !document_uuid_valid(rig_uuid) || !alias || !*alias || strlen(alias) >= 64)
      return false;
   for (const unsigned char *p = (const unsigned char *)alias; *p; p++) {
      if (!g_ascii_isalnum(*p) && *p != '_' && *p != '-')
         return false;
   }
   for (unsigned i = 0; i < doc->rig_count; i++) {
      if (!g_ascii_strcasecmp(doc->rigs[i].uuid, rig_uuid)) {
         if (page_id) {
            char id[128];
            g_snprintf(id, sizeof(id), "%s.backend", alias);
            *page_id = rr_audio_route_page_of(doc, id);
         }
         return true;
      }
   }
   if (doc->rig_count >= RR_AUDIO_ROUTE_MAX_RIGS || !doc->page_count)
      return false;
   static const struct { const char *name; double x, y; } slots[RR_AUDIO_ROUTE_RIG_BLOCKS] = {
      {"backend", 390., 290.},
      {"device.rx.hq", 40., 40.},
      {"mix.rx.hq", 390., 40.},
      {"src.rx", 740., 40.},
      {"mix.rx.16", 1090., 40.},
      {"gain.codec", 1440., 40.},
      {"transport.rx", 1790., 40.},
      {"gain.modem", 1440., 290.},
      {"modem.audio", 1790., 290.},
      {"transport.tx", 40., 560.},
      {"mix.tx.16", 390., 560.},
      {"src.tx", 740., 560.},
      {"mix.tx.hq", 1090., 560.},
      {"device.tx.hq", 1440., 560.}
   };
   /* Build a candidate, then publish only after all placements and the
    * routing serializer validate. Never leave a half-provisioned rig. */
   rr_audio_route_document_t *candidate = g_memdup2(doc, sizeof(*doc));
   if (!candidate)
      return false;
   /* A rig is a logical graph resource, not a page. Add it to the
    * existing default page and let the operator move its connected chain
    * to another page later if desired. Offset each new chain vertically
    * so it doesn't obscure any existing rig. */
   const unsigned page = candidate->pages[0].id;
   const double offset_y = 850. * candidate->rig_count;
   bool ok = true;
   rr_audio_route_rig_t *rig = rr_audio_route_document_ensure(candidate, rig_uuid);
   ok = ok && rig != NULL;
   if (ok) {
      for (unsigned i = 0; i < RR_AUDIO_ROUTE_RIG_BLOCKS && ok; i++) {
         char block_id[128];
         int written = g_snprintf(block_id, sizeof(block_id), "%s.%s", alias, slots[i].name);
         rig->placed[i] = true;
         rig->x[i] = slots[i].x;
         rig->y[i] = slots[i].y + offset_y;
         ok = written > 0 && written < (int)sizeof(block_id) && rr_audio_route_page_move(candidate, block_id, page);
      }
   }
   if (ok) {
      char *formatted = rr_audio_route_document_format(candidate);
      ok = formatted != NULL;
      g_free(formatted);
   }
   if (ok) {
      *doc = *candidate;
      if (page_id)
         *page_id = page;
   }
   g_free(candidate);
   return ok;
}
bool rr_audio_route_document_add_virtual_sound(rr_audio_route_document_t *doc, const char *host,
                                               unsigned *slot, unsigned *capture_index) {
   if (!doc || !host || (strcmp(host, "rrserver") && strcmp(host, "rrclient")) ||
       doc->capture_count >= RR_AUDIO_ROUTE_MAX_CAPTURES || doc->sink_count >= RR_AUDIO_ROUTE_MAX_SINKS)
      return false;
   bool used[RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES] = {0};
   for (unsigned i = 0; i < doc->capture_count; i++)
      if (doc->captures[i].virtual_slot > 0 && doc->captures[i].virtual_slot <= RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES)
         used[doc->captures[i].virtual_slot - 1u] = true;
   unsigned free_slot = 0;
   while (free_slot < RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES && used[free_slot])
      free_slot++;
   if (free_slot == RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES)
      return false;
   rr_audio_route_document_t *next = g_memdup2(doc, sizeof(*doc));
   if (!next)
      return false;
   const unsigned c = next->capture_count++, s = next->sink_count++;
   rr_audio_route_capture_node_t *mic = &next->captures[c];
   rr_audio_route_sink_node_t *speaker = &next->sinks[s];
   *mic = (rr_audio_route_capture_node_t){.virtual_slot = free_slot + 1u, .sink_ref = s + 1u,
                                           .sample_rate_hz = 48000, .channels = 2,
                                           .x = 60. + c * 380., .y = 1050. + c * 220.};
   *speaker = (rr_audio_route_sink_node_t){.sample_rate_hz = 48000, .channels = 2,
                                            .x = mic->x, .y = mic->y};
   g_snprintf(mic->name, sizeof(mic->name), "pulse:%s-dsp%u-tx.monitor", host, free_slot);
   g_snprintf(speaker->name, sizeof(speaker->name), "pulse:%s-dsp%u-rx-internal", host, free_slot);
   char *saved = rr_audio_route_document_format(next);
   const bool ok = saved != NULL;
   g_free(saved);
   if (ok) {
      *doc = *next;
      if (slot)
         *slot = free_slot;
      if (capture_index)
         *capture_index = c;
   }
   g_free(next);
   return ok;
}
rr_audio_route_state_t rr_audio_route_document_state(const rr_audio_route_document_t *doc, const char *rig_uuid) {
   if (!doc) {
      return (rr_audio_route_state_t){.remote_rx = true,
                                      .serial_rx = true,
                                      .capture_to_rx = true,
                                      .tx_playback = true,
                                      .playback_to_device = true,
                                      .modem_input_enabled = true,
                                      .ptt_control_enabled = true,
                                      .talkback_to_codec = true,
                                      .remote_gain_percent = 100,
                                      .serial_gain_percent = 100};
   }
   if (rig_uuid) {
      for (unsigned i = 0; i < doc->rig_count; i++) {
         if (!g_ascii_strcasecmp(doc->rigs[i].uuid, rig_uuid)) {
            return doc->rigs[i].state;
         }
      }
   }
   return doc->defaults;
}
static bool document_device_valid(const char *device);
/* Physical endpoints and cables are explicit graph objects. Unlike a
 * per-rig sink override, these may be shared by multiple rigs. */
static bool document_sink_node_valid(const rr_audio_route_sink_node_t *node) {
   return node && document_device_valid(node->name) && *node->name && (node->sample_rate_hz == 44100 || node->sample_rate_hz == 48000) &&
          (node->channels == 2 || node->channels == 4 || node->channels == 6 || node->channels == 8) && isfinite(node->x) && isfinite(node->y) &&
          node->x >= 0 && node->x <= 100000 && node->y >= 0 && node->y <= 100000;
}
static bool document_sink_edge_valid(const rr_audio_route_document_t *doc, const rr_audio_route_sink_edge_t *edge) {
   return doc && edge && document_uuid_valid(edge->rig_uuid) && edge->source_channel < 2 && edge->sink_index < doc->sink_count &&
          edge->sink_channel < doc->sinks[edge->sink_index].channels && edge->gain_percent <= 200;
}
static bool document_capture_node_valid(const rr_audio_route_document_t *doc, const rr_audio_route_capture_node_t *node) {
   if (!doc || !node)
      return false;
   if (node->virtual_slot) {
      if (node->virtual_slot > RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES || !node->sink_ref || node->sink_ref > doc->sink_count ||
          node->channels != 2 || node->sample_rate_hz != 48000)
         return false;
      /* This flag creates host-owned Pulse modules; never permit a saved
       * graph to designate arbitrary physical hardware as virtual. */
      bool names_ok = false;
      for (unsigned host = 0; host < 2; host++) {
         const char *owner = host ? "rrclient" : "rrserver";
         char input[96], output[96];
         g_snprintf(input, sizeof(input), "pulse:%s-dsp%u-tx.monitor", owner, node->virtual_slot - 1u);
         g_snprintf(output, sizeof(output), "pulse:%s-dsp%u-rx-internal", owner, node->virtual_slot - 1u);
         const rr_audio_route_sink_node_t *sink = &doc->sinks[node->sink_ref - 1u];
         if (!strcmp(node->name, input) && !strcmp(sink->name, output) &&
             sink->channels == 2 && sink->sample_rate_hz == 48000)
            names_ok = true;
      }
      if (!names_ok)
         return false;
   }
   return doc && node &&
          ((node->channels == 0 && !node->name[0] && !node->sample_rate_hz) ||
           (document_device_valid(node->name) && *node->name && (node->sample_rate_hz == 44100 || node->sample_rate_hz == 48000) &&
            (node->channels == 1 || node->channels == 2))) &&
          (!node->sink_ref || node->sink_ref <= doc->sink_count) && (node->channels != 0 || node->sink_ref != 0) && isfinite(node->x) && isfinite(node->y) &&
          node->x >= 0 && node->x <= 100000 && node->y >= 0 && node->y <= 100000;
}
static bool document_capture_edge_valid(const rr_audio_route_document_t *doc, const rr_audio_route_capture_edge_t *edge) {
   return doc && edge && edge->capture_index < doc->capture_count && edge->source_channel < doc->captures[edge->capture_index].channels &&
          edge->target_channel < 2 && edge->gain_percent <= 200 && document_uuid_valid(edge->rig_uuid);
}
static bool document_modem_name_valid(const char *name) {
   if (!name || !*name || strlen(name) >= 96 || !g_utf8_validate(name, -1, NULL)) {
      return false;
   }
   for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
      if (*p < 32 || *p == 127) {
         return false;
      }
   }
   return true;
}
static bool document_sdr_name_valid(const char *name) {
   if (!name || !*name || strlen(name) >= 64) {
      return false;
   }
   for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
      if (!g_ascii_isalnum(*p) && *p != '_' && *p != '-' && *p != '.') {
         return false;
      }
   }
   return strstr(name, ".slice") != NULL;
}
rr_audio_route_sdr_t *rr_audio_route_document_sdr(rr_audio_route_document_t *doc, const char *name, bool create) {
   if (!doc || !document_sdr_name_valid(name) || doc->sdr_count > RR_AUDIO_ROUTE_MAX_SDR_SLICES) {
      return NULL;
   }
   for (unsigned i = 0; i < doc->sdr_count; i++) {
      if (!strcmp(doc->sdrs[i].name, name)) {
         return &doc->sdrs[i];
      }
   }
   if (!create || doc->sdr_count == RR_AUDIO_ROUTE_MAX_SDR_SLICES) {
      return NULL;
   }
   rr_audio_route_sdr_t *row = &doc->sdrs[doc->sdr_count++];
   memset(row, 0, sizeof(*row));
   g_strlcpy(row->name, name, sizeof(row->name));
   for (unsigned i = 0; i < 3; i++) {
      row->edges[i] = true;
   }
   return row;
}
bool rr_audio_route_document_sdr_edge(const rr_audio_route_document_t *doc, const char *name, unsigned edge) {
   if (edge >= 3) {
      return false;
   }
   if (doc && name) {
      for (unsigned i = 0; i < doc->sdr_count; i++) {
         if (!strcmp(doc->sdrs[i].name, name)) {
            return doc->sdrs[i].edges[edge];
         }
      }
   }
   return true; /* no override: complete default RX chain */
}
rr_audio_route_modem_t *rr_audio_route_document_modem(rr_audio_route_document_t *doc, const char *rig_uuid, const char *name, bool create) {
   if (!doc || !document_uuid_valid(rig_uuid) || !document_modem_name_valid(name) || doc->modem_count > RR_AUDIO_ROUTE_MAX_MODEMS) {
      return NULL;
   }
   for (unsigned i = 0; i < doc->modem_count; i++) {
      rr_audio_route_modem_t *modem = &doc->modems[i];
      if (!g_ascii_strcasecmp(modem->rig_uuid, rig_uuid) && !strcmp(modem->name, name)) {
         return modem;
      }
   }
   if (!create || doc->modem_count == RR_AUDIO_ROUTE_MAX_MODEMS) {
      return NULL;
   }
   rr_audio_route_modem_t *modem = &doc->modems[doc->modem_count++];
   memset(modem, 0, sizeof(*modem));
   g_strlcpy(modem->rig_uuid, rig_uuid, sizeof(modem->rig_uuid));
   g_strlcpy(modem->name, name, sizeof(modem->name));
   rr_audio_route_state_t inherited = rr_audio_route_document_state(doc, rig_uuid);
   modem->network = inherited.aux_to_transport;
   modem->playback = inherited.aux_to_playback;
   modem->hq_input = true;
   return modem;
}
void rr_audio_route_document_modem_state(const rr_audio_route_document_t *doc, const char *rig_uuid, const char *name, bool *network, bool *playback) {
   rr_audio_route_state_t route = rr_audio_route_document_state(doc, rig_uuid);
   bool to_network = route.aux_to_transport;
   bool to_playback = route.aux_to_playback;
   if (doc && rig_uuid && name) {
      for (unsigned i = 0; i < doc->modem_count; i++) {
         const rr_audio_route_modem_t *modem = &doc->modems[i];
         if (!g_ascii_strcasecmp(modem->rig_uuid, rig_uuid) && !strcmp(modem->name, name)) {
            if (!modem->inherit_routing) {
               to_network = modem->network;
               to_playback = modem->playback;
            }
            break;
         }
      }
   }
   if (network) {
      *network = to_network;
   }
   if (playback) {
      *playback = to_playback;
   }
}
bool rr_audio_route_document_modem_hq_input(const rr_audio_route_document_t *doc, const char *rig_uuid, const char *name) {
   if (doc && rig_uuid && name) {
      for (unsigned i = 0; i < doc->modem_count; i++) {
         const rr_audio_route_modem_t *m = &doc->modems[i];
         if (!g_ascii_strcasecmp(m->rig_uuid, rig_uuid) && !strcmp(m->name, name)) {
            return m->hq_input;
         }
      }
   }
   return true; /* existing routing documents retain their live default */
}
static bool document_state_valid(const rr_audio_route_state_t *state) {
   return state && state->remote_gain_percent <= 200 && state->serial_gain_percent <= 200;
}
static bool document_endpoint_valid(const char *device) {
   if (!device || strlen(device) > 255 || !g_utf8_validate(device, -1, NULL)) {
      return false;
   }
   for (const unsigned char *p = (const unsigned char *)device; *p; p++) {
      if (*p < 32 || *p == 127) {
         return false;
      }
   }
   return true;
}
static bool document_device_valid(const char *device) {
   return document_endpoint_valid(device) && strcmp(device,"none");
}
static bool document_read_endpoint(GKeyFile *kf, const char *group, const char *key, char dest[256]) {
   if (!g_key_file_has_key(kf,group,key,NULL)) {dest[0]=0; return true;}
   gchar *value=g_key_file_get_string(kf,group,key,NULL);
   bool valid=document_endpoint_valid(value);
   if (valid) g_strlcpy(dest,value,256);
   g_free(value);
   return valid;
}
static bool document_read_device(GKeyFile *kf, const char *group, const char *key, char dest[256]) {
   if (!g_key_file_has_key(kf, group, key, NULL)) {
      dest[0] = 0;
      return true;
   }
   gchar *value = g_key_file_get_string(kf, group, key, NULL);
   bool valid = document_device_valid(value);
   if (valid) {
      g_strlcpy(dest, value, 256);
   }
   g_free(value);
   return valid;
}
static bool document_keys_valid(GKeyFile *kf, const char *group, bool root) {
   static const char *allowed[] = {"rig_rx_remote_rx",     "rig_rx_serial_rx",    "capture_to_rx",     "tx_playback",           "remote_gain_percent",
                                   "serial_gain_percent",  "capture_device",      "capture_channel",   "playback_device",       "playback_to_device",
                                   "source_endpoint", "sink_endpoint",
                                   "modem_input_enabled",  "ptt_control_enabled", "playback_channels", "playback_left_channel", "playback_right_channel",
                                   "talkback_to_codec",    "talkback_to_serial",  "capture_monitor",   "aux_to_transport",      "aux_to_playback",
                                   "frequency_source_rig", "mode_source_rig"};
   GError *error = NULL;
   gsize count = 0;
   gchar **keys = g_key_file_get_keys(kf, group, &count, &error);
   if (error) {
      g_clear_error(&error);
      return false;
   }
   bool valid = true;
   for (gsize i = 0; i < count; i++) {
      bool known = root && (!strcmp(keys[i], "version") || !strcmp(keys[i], "next-page-id"));
      for (unsigned k = 0; k < G_N_ELEMENTS(allowed); k++) {
         if (!strcmp(keys[i], allowed[k])) {
            known = true;
            break;
         }
      }
      if (!root && strlen(keys[i]) >= 2 && (keys[i][0] == 'x' || keys[i][0] == 'y')) {
         char *end = NULL;
         unsigned long n = strtoul(keys[i] + 1, &end, 10);
         if (end != keys[i] + 1 && !*end && n < RR_AUDIO_ROUTE_RIG_BLOCKS) {
            known = true;
         }
      }
      if (!known) {
         valid = false;
         break;
      }
   }
   g_strfreev(keys);
   return valid;
}
static bool document_group_keys(GKeyFile *file, const char *group, const char *const *allowed, size_t required) {
   GError *error = NULL;
   gsize count = 0;
   gchar **keys = g_key_file_get_keys(file, group, &count, &error);
   bool valid = !error && count == required;
   for (gsize i = 0; i < count && valid; i++) {
      bool found = false;
      for (size_t j = 0; j < required; j++) {
         if (!strcmp(keys[i], allowed[j])) {
            found = true;
            break;
         }
      }
      if (!found) {
         valid = false;
      }
   }
   g_clear_error(&error);
   g_strfreev(keys);
   return valid;
}
static bool document_group_index(const char *group, const char *prefix, unsigned max, unsigned *out) {
   if (!g_str_has_prefix(group, prefix)) {
      return false;
   }
   const char *digits = group + strlen(prefix);
   if (!*digits || (*digits == '0' && digits[1])) {
      return false;
   }
   for (const char *p = digits; *p; p++) {
      if (!g_ascii_isdigit(*p)) {
         return false;
      }
   }
   char *end = NULL;
   guint64 index = g_ascii_strtoull(digits, &end, 10);
   if (!end || *end || index >= max) {
      return false;
   }
   *out = (unsigned)index;
   return true;
}
static bool document_read_state(GKeyFile *file, const char *group, rr_audio_route_state_t *state) {
   static const char *bools[] = {"rig_rx_remote_rx",  "rig_rx_serial_rx",   "capture_to_rx",  "tx_playback",
                                 "talkback_to_codec", "talkback_to_serial", "capture_monitor"};
   static const char *gains[] = {"remote_gain_percent", "serial_gain_percent"};
   GError *e = NULL;
   gboolean values[G_N_ELEMENTS(bools)];
   int levels[G_N_ELEMENTS(gains)];
   for (unsigned i = 0; i < G_N_ELEMENTS(bools); i++) {
      values[i] = g_key_file_get_boolean(file, group, bools[i], &e);
      if (e) {
         g_clear_error(&e);
         return false;
      }
   }
   for (unsigned i = 0; i < G_N_ELEMENTS(gains); i++) {
      levels[i] = g_key_file_get_integer(file, group, gains[i], &e);
      if (e || levels[i] < 0 || levels[i] > 200) {
         g_clear_error(&e);
         return false;
      }
   }
   bool aux_to_transport = false;
   if (g_key_file_has_key(file, group, "aux_to_transport", NULL)) {
      aux_to_transport = g_key_file_get_boolean(file, group, "aux_to_transport", &e);
      if (e) {
         g_clear_error(&e);
         return false;
      }
   }
   bool aux_to_playback = false;
   if (g_key_file_has_key(file, group, "aux_to_playback", NULL)) {
      aux_to_playback = g_key_file_get_boolean(file, group, "aux_to_playback", &e);
      if (e) {
         g_clear_error(&e);
         return false;
      }
   }
   bool playback_to_device = true;
   if (g_key_file_has_key(file, group, "playback_to_device", NULL)) {
      playback_to_device = g_key_file_get_boolean(file, group, "playback_to_device", &e);
      if (e) {
         g_clear_error(&e);
         return false;
      }
   }
   bool modem_input_enabled = true;
   if (g_key_file_has_key(file, group, "modem_input_enabled", NULL)) {
      modem_input_enabled = g_key_file_get_boolean(file, group, "modem_input_enabled", &e);
      if (e) {
         g_clear_error(&e);
         return false;
      }
   }
   bool ptt_control_enabled = true;
   if (g_key_file_has_key(file, group, "ptt_control_enabled", NULL)) {
      ptt_control_enabled = g_key_file_get_boolean(file, group, "ptt_control_enabled", &e);
      if (e) {
         g_clear_error(&e);
         return false;
      }
   }
   *state = (rr_audio_route_state_t){.remote_rx = values[0],
                                     .serial_rx = values[1],
                                     .capture_to_rx = values[2],
                                     .tx_playback = values[3],
                                     .talkback_to_codec = values[4],
                                     .talkback_to_serial = values[5],
                                     .capture_monitor = values[6],
                                     .aux_to_transport = aux_to_transport,
                                     .aux_to_playback = aux_to_playback,
                                     .playback_to_device = playback_to_device,
                                     .modem_input_enabled = modem_input_enabled,
                                     .ptt_control_enabled = ptt_control_enabled,
                                     .remote_gain_percent = (unsigned)levels[0],
                                     .serial_gain_percent = (unsigned)levels[1]};
   return true;
}
static void document_write_state(GKeyFile *file, const char *group, const rr_audio_route_state_t *state) {
   g_key_file_set_boolean(file, group, "rig_rx_remote_rx", state->remote_rx);
   g_key_file_set_boolean(file, group, "rig_rx_serial_rx", state->serial_rx);
   g_key_file_set_boolean(file, group, "capture_to_rx", state->capture_to_rx);
   g_key_file_set_boolean(file, group, "tx_playback", state->tx_playback);
   g_key_file_set_boolean(file, group, "playback_to_device", state->playback_to_device);
   g_key_file_set_boolean(file, group, "modem_input_enabled", state->modem_input_enabled);
   g_key_file_set_boolean(file, group, "ptt_control_enabled", state->ptt_control_enabled);
   g_key_file_set_boolean(file, group, "talkback_to_codec", state->talkback_to_codec);
   g_key_file_set_boolean(file, group, "talkback_to_serial", state->talkback_to_serial);
   g_key_file_set_boolean(file, group, "capture_monitor", state->capture_monitor);
   g_key_file_set_boolean(file, group, "aux_to_transport", state->aux_to_transport);
   g_key_file_set_boolean(file, group, "aux_to_playback", state->aux_to_playback);
   g_key_file_set_integer(file, group, "remote_gain_percent", (int)state->remote_gain_percent);
   g_key_file_set_integer(file, group, "serial_gain_percent", (int)state->serial_gain_percent);
}
/* Control graph loops cannot be clocked safely. Each numeric/enum input
 * has at most one upstream driver, and edges are directional. */
static bool document_vfo_controls_acyclic(const rr_audio_route_document_t *doc) {
   if (!doc || doc->rig_count > RR_AUDIO_ROUTE_MAX_RIGS) {
      return false;
   }
   for (unsigned part = 0; part < 2; part++) {
      for (unsigned start = 0; start < doc->rig_count; start++) {
         const rr_audio_route_rig_t *current = &doc->rigs[start];
         for (unsigned depth = 0; depth <= doc->rig_count; depth++) {
            const char *source = part ? current->mode_source_rig : current->frequency_source_rig;
            if (!*source) {
               break;
            }
            const rr_audio_route_rig_t *next = NULL;
            for (unsigned j = 0; j < doc->rig_count; j++) {
               if (!strcmp(doc->rigs[j].uuid, source)) {
                  next = &doc->rigs[j];
                  break;
               }
            }
            if (!next) {
               break;
            } /* external live rig with no override */
            if (!strcmp(next->uuid, doc->rigs[start].uuid) || depth == doc->rig_count) {
               return false;
            }
            current = next;
         }
      }
   }
   return true;
}
char *rr_audio_route_document_format(const rr_audio_route_document_t *doc) {
   if (!doc || doc->rig_count > RR_AUDIO_ROUTE_MAX_RIGS || !document_state_valid(&doc->defaults) || !document_vfo_controls_acyclic(doc)) {
      return NULL;
   }
   GKeyFile *kf = g_key_file_new();
   g_key_file_set_integer(kf, "audio-routing", "version", 6);
   document_write_state(kf, "audio-routing", &doc->defaults);
   if (doc->page_count < 1 || doc->page_count > RR_AUDIO_ROUTE_MAX_PAGES || doc->page_block_count > RR_AUDIO_ROUTE_MAX_PAGE_BLOCKS) {
      g_key_file_unref(kf);
      return NULL;
   }
   g_key_file_set_integer(kf, "audio-routing", "next-page-id", (gint)doc->next_page_id);
   for (unsigned i = 0; i < doc->page_count; i++) {
      const rr_audio_route_page_t *page = &doc->pages[i];
      if (!page->id || !document_page_text_valid(page->title, 80) || !document_page_text_valid(page->description, 256)) {
         g_key_file_unref(kf);
         return NULL;
      }
      char group[40];
      g_snprintf(group, sizeof(group), "page.%u", page->id);
      g_key_file_set_string(kf, group, "title", page->title);
      g_key_file_set_string(kf, group, "description", page->description);
   }
   if (doc->trunk_count > RR_AUDIO_ROUTE_MAX_TRUNKS) {
      g_key_file_unref(kf);
      return NULL;
   }
   for (unsigned i = 0; i < doc->trunk_count; i++) {
      const rr_audio_route_trunk_t *t = &doc->trunks[i];
      if (!*t->id || !memchr(t->label, 0, sizeof(t->label)) || !audio_trunk_label_valid(t->label) ||
          t->circuits > RR_AUDIO_ROUTE_TRUNK_MAX_CIRCUITS || !rr_audio_route_page_valid(doc, t->page[0]) ||
          !rr_audio_route_page_valid(doc, t->page[1])) {
         g_key_file_unref(kf);
         return NULL;
      }
      char group[48];
      g_snprintf(group, sizeof(group), "trunk.%u", i);
      g_key_file_set_string(kf, group, "id", t->id);
      g_key_file_set_string(kf, group, "label", t->label);
      for (unsigned end = 0; end < 2; end++) {
         char key[24];
         g_snprintf(key, sizeof(key), "page%u", end);
         g_key_file_set_integer(kf, group, key, (int)t->page[end]);
         g_snprintf(key, sizeof(key), "x%u", end);
         g_key_file_set_double(kf, group, key, t->x[end]);
         g_snprintf(key, sizeof(key), "y%u", end);
         g_key_file_set_double(kf, group, key, t->y[end]);
      }
      for (unsigned k = 0; k < t->circuits; k++) {
         const rr_audio_route_trunk_circuit_t *ch = &t->channel[k];
         g_snprintf(group, sizeof(group), "trunk-wire.%u.%u", i, k);
         g_key_file_set_integer(kf, group, "type", (int)ch->type);
         g_key_file_set_integer(kf, group, "role", (int)ch->role);
         g_key_file_set_integer(kf, group, "direction", (int)ch->direction);
         g_key_file_set_string(kf, group, "source", ch->source);
         g_key_file_set_string(kf, group, "destination", ch->destination);
         g_key_file_set_integer(kf, group, "source_pin", (int)ch->source_pin);
         g_key_file_set_integer(kf, group, "destination_pin", (int)ch->destination_pin);
      }
   }
   for (unsigned i = 0; i < doc->page_block_count; i++) {
      const rr_audio_route_page_block_t *p = &doc->page_blocks[i];
      if (!*p->block_id || !rr_audio_route_page_valid(doc, p->page_id)) {
         g_key_file_unref(kf);
         return NULL;
      }
      char group[40];
      g_snprintf(group, sizeof(group), "placement.%u", i);
      g_key_file_set_string(kf, group, "block", p->block_id);
      g_key_file_set_integer(kf, group, "page", (gint)p->page_id);
   }
   bool valid = true;
   for (unsigned i = 0; i < doc->rig_count && valid; i++) {
      const rr_audio_route_rig_t *rig = &doc->rigs[i];
      if (!document_uuid_valid(rig->uuid) || !document_state_valid(&rig->state)) {
         valid = false;
         break;
      }
      char group[80];
      g_snprintf(group, sizeof(group), "rig.%s", rig->uuid);
      document_write_state(kf, group, &rig->state);
      if (!document_device_valid(rig->capture_device) || !document_device_valid(rig->playback_device) ||
          !document_endpoint_valid(rig->source_endpoint) || !document_endpoint_valid(rig->sink_endpoint)) {
         valid = false;
         break;
      }
      if (rig->playback_channels &&
          ((rig->playback_channels != 2 && rig->playback_channels != 4 && rig->playback_channels != 6 && rig->playback_channels != 8) ||
           rig->playback_left_channel >= rig->playback_channels || rig->playback_right_channel >= rig->playback_channels)) {
         valid = false;
         break;
      }
      if (rig->frequency_source_rig[0]) {
         if (!document_uuid_valid(rig->frequency_source_rig) || !strcmp(rig->frequency_source_rig, rig->uuid)) {
            valid = false;
            break;
         }
         g_key_file_set_string(kf, group, "frequency_source_rig", rig->frequency_source_rig);
      }
      if (rig->mode_source_rig[0]) {
         if (!document_uuid_valid(rig->mode_source_rig) || !strcmp(rig->mode_source_rig, rig->uuid)) {
            valid = false;
            break;
         }
         g_key_file_set_string(kf, group, "mode_source_rig", rig->mode_source_rig);
      }
      if (rig->playback_channels) {
         g_key_file_set_integer(kf, group, "playback_channels", (int)rig->playback_channels);
         g_key_file_set_integer(kf, group, "playback_left_channel", (int)rig->playback_left_channel);
         g_key_file_set_integer(kf, group, "playback_right_channel", (int)rig->playback_right_channel);
      }
      if (rig->capture_channel > 2) {
         valid = false;
         break;
      }
      if (rig->capture_channel) {
         g_key_file_set_integer(kf, group, "capture_channel", (int)rig->capture_channel - 1);
      }
      if (rig->capture_device[0]) {
         g_key_file_set_string(kf, group, "capture_device", rig->capture_device);
      }
      if (rig->source_endpoint[0]) {
         g_key_file_set_string(kf, group, "source_endpoint", rig->source_endpoint);
      }
      if (rig->sink_endpoint[0]) {
         g_key_file_set_string(kf, group, "sink_endpoint", rig->sink_endpoint);
      }
      if (rig->playback_device[0]) {
         g_key_file_set_string(kf, group, "playback_device", rig->playback_device);
      }
      for (unsigned p = 0; p < RR_AUDIO_ROUTE_RIG_BLOCKS; p++) {
         if (!rig->placed[p]) {
            continue;
         }
         if (!isfinite(rig->x[p]) || !isfinite(rig->y[p]) || rig->x[p] < 0. || rig->y[p] < 0. || rig->x[p] > 100000. || rig->y[p] > 100000.) {
            valid = false;
            break;
         }
         char key[24];
         g_snprintf(key, sizeof(key), "x%u", p);
         g_key_file_set_double(kf, group, key, rig->x[p]);
         g_snprintf(key, sizeof(key), "y%u", p);
         g_key_file_set_double(kf, group, key, rig->y[p]);
      }
   }
   if (doc->sdr_count > RR_AUDIO_ROUTE_MAX_SDR_SLICES) {
      valid = false;
   }
   for (unsigned i = 0; i < doc->sdr_count && valid; i++) {
      const rr_audio_route_sdr_t *slice = &doc->sdrs[i];
      if (!document_sdr_name_valid(slice->name)) {
         valid = false;
         break;
      }
      for (unsigned j = 0; j < i; j++) {
         if (!strcmp(slice->name, doc->sdrs[j].name)) {
            valid = false;
            break;
         }
      }
      if (!valid) {
         break;
      }
      char group[32];
      g_snprintf(group, sizeof(group), "sdr.%u", i);
      g_key_file_set_string(kf, group, "name", slice->name);
      if (slice->frequency_source_rig[0]) {
         if (!document_uuid_valid(slice->frequency_source_rig)) {
            valid = false;
            break;
         }
         g_key_file_set_string(kf, group, "frequency_source_rig", slice->frequency_source_rig);
      }
      if (slice->mode_source_rig[0]) {
         if (!document_uuid_valid(slice->mode_source_rig)) {
            valid = false;
            break;
         }
         g_key_file_set_string(kf, group, "mode_source_rig", slice->mode_source_rig);
      }
      for (unsigned edge = 0; edge < 3; edge++) {
         char key[16];
         g_snprintf(key, sizeof(key), "edge%u", edge);
         g_key_file_set_boolean(kf, group, key, slice->edges[edge]);
      }
      for (unsigned node = 0; node < RR_AUDIO_ROUTE_SDR_BLOCKS; node++) {
         if (!slice->placed[node]) {
            continue;
         }
         if (!isfinite(slice->x[node]) || !isfinite(slice->y[node]) || slice->x[node] < 0. || slice->y[node] < 0. || slice->x[node] > 100000. ||
             slice->y[node] > 100000.) {
            valid = false;
            break;
         }
         char key[16];
         g_snprintf(key, sizeof(key), "x%u", node);
         g_key_file_set_double(kf, group, key, slice->x[node]);
         g_snprintf(key, sizeof(key), "y%u", node);
         g_key_file_set_double(kf, group, key, slice->y[node]);
      }
   }
   if (doc->sink_count > RR_AUDIO_ROUTE_MAX_SINKS || doc->sink_edge_count > RR_AUDIO_ROUTE_MAX_SINK_EDGES) {
      valid = false;
   }
   for (unsigned i = 0; i < doc->sink_count && valid; i++) {
      const rr_audio_route_sink_node_t *node = &doc->sinks[i];
      if (!document_sink_node_valid(node)) {
         valid = false;
         break;
      }
      for (unsigned j = 0; j < i; j++) {
         if (!strcmp(node->name, doc->sinks[j].name)) {
            valid = false;
            break;
         }
      }
      if (!valid) {
         break;
      }
      char group[32];
      g_snprintf(group, sizeof(group), "sink.%u", i);
      g_key_file_set_string(kf, group, "name", node->name);
      g_key_file_set_integer(kf, group, "rate", (gint)node->sample_rate_hz);
      g_key_file_set_integer(kf, group, "channels", (gint)node->channels);
      g_key_file_set_double(kf, group, "x", node->x);
      g_key_file_set_double(kf, group, "y", node->y);
   }
   for (unsigned i = 0; i < doc->sink_edge_count && valid; i++) {
      const rr_audio_route_sink_edge_t *edge = &doc->sink_edges[i];
      if (!document_sink_edge_valid(doc, edge)) {
         valid = false;
         break;
      }
      for (unsigned j = 0; j < i; j++) {
         const rr_audio_route_sink_edge_t *prior = &doc->sink_edges[j];
         if (!strcmp(prior->rig_uuid, edge->rig_uuid) && prior->source_channel == edge->source_channel && prior->sink_index == edge->sink_index &&
             prior->sink_channel == edge->sink_channel) {
            valid = false;
            break;
         }
      }
      if (!valid) {
         break;
      }
      char group[32];
      g_snprintf(group, sizeof(group), "sink-edge.%u", i);
      g_key_file_set_string(kf, group, "rig_uuid", edge->rig_uuid);
      g_key_file_set_integer(kf, group, "source_channel", (gint)edge->source_channel);
      g_key_file_set_integer(kf, group, "sink_index", (gint)edge->sink_index);
      g_key_file_set_integer(kf, group, "sink_channel", (gint)edge->sink_channel);
      g_key_file_set_integer(kf, group, "gain_percent", (gint)edge->gain_percent);
   }
   if (doc->capture_count > RR_AUDIO_ROUTE_MAX_CAPTURES || doc->capture_edge_count > RR_AUDIO_ROUTE_MAX_CAPTURE_EDGES) {
      valid = false;
   }
   for (unsigned i = 0; i < doc->capture_count && valid; i++) {
      const rr_audio_route_capture_node_t *node = &doc->captures[i];
      if (!document_capture_node_valid(doc, node)) {
         valid = false;
         break;
      }
      for (unsigned j = 0; j < i; j++) {
         if ((node->name[0] && !strcmp(node->name, doc->captures[j].name)) || (node->sink_ref && node->sink_ref == doc->captures[j].sink_ref) ||
             (node->virtual_slot && node->virtual_slot == doc->captures[j].virtual_slot)) {
            valid = false;
         }
      }
      if (!valid) {
         break;
      }
      char group[32];
      g_snprintf(group, sizeof(group), "capture.%u", i);
      g_key_file_set_string(kf, group, "name", node->name);
      g_key_file_set_integer(kf, group, "rate", (int)node->sample_rate_hz);
      g_key_file_set_integer(kf, group, "channels", (int)node->channels);
      g_key_file_set_double(kf, group, "x", node->x);
      g_key_file_set_double(kf, group, "y", node->y);
      if (node->sink_ref) {
         g_key_file_set_integer(kf, group, "sink_ref", (int)node->sink_ref);
      }
      if (node->virtual_slot)
         g_key_file_set_integer(kf, group, "virtual_slot", (int)node->virtual_slot);
   }
   for (unsigned i = 0; i < doc->capture_edge_count && valid; i++) {
      const rr_audio_route_capture_edge_t *edge = &doc->capture_edges[i];
      if (!document_capture_edge_valid(doc, edge)) {
         valid = false;
         break;
      }
      for (unsigned j = 0; j < i; j++) {
         const rr_audio_route_capture_edge_t *old = &doc->capture_edges[j];
         if (old->capture_index == edge->capture_index && old->source_channel == edge->source_channel && !g_ascii_strcasecmp(old->rig_uuid, edge->rig_uuid) &&
             old->target_channel == edge->target_channel) {
            valid = false;
         }
      }
      if (!valid) {
         break;
      }
      char group[32];
      g_snprintf(group, sizeof(group), "capture-edge.%u", i);
      g_key_file_set_integer(kf, group, "capture_index", (int)edge->capture_index);
      g_key_file_set_integer(kf, group, "source_channel", (int)edge->source_channel);
      g_key_file_set_string(kf, group, "rig_uuid", edge->rig_uuid);
      g_key_file_set_integer(kf, group, "target_channel", (int)edge->target_channel);
      g_key_file_set_integer(kf, group, "gain_percent", (int)edge->gain_percent);
   }
   if (doc->modem_count > RR_AUDIO_ROUTE_MAX_MODEMS) {
      valid = false;
   }
   for (unsigned i = 0; i < doc->modem_count && valid; i++) {
      const rr_audio_route_modem_t *modem = &doc->modems[i];
      if (!document_uuid_valid(modem->rig_uuid) || !document_modem_name_valid(modem->name)) {
         valid = false;
         break;
      }
      for (unsigned j = 0; j < i; j++) {
         if (!g_ascii_strcasecmp(doc->modems[j].rig_uuid, modem->rig_uuid) && !strcmp(doc->modems[j].name, modem->name)) {
            valid = false;
            break;
         }
      }
      if (!valid) {
         break;
      }
      char group[32];
      g_snprintf(group, sizeof(group), "modem.%u", i);
      g_key_file_set_string(kf, group, "rig_uuid", modem->rig_uuid);
      g_key_file_set_string(kf, group, "name", modem->name);
      g_key_file_set_boolean(kf, group, "network", modem->network);
      g_key_file_set_boolean(kf, group, "playback", modem->playback);
      if (!modem->hq_input) {
         g_key_file_set_boolean(kf, group, "hq_input", FALSE);
      }
      if (modem->inherit_routing) {
         g_key_file_set_boolean(kf, group, "inherit_routing", TRUE);
      }
      if (modem->placed) {
         if (!isfinite(modem->x) || !isfinite(modem->y) || modem->x < 0. || modem->y < 0. || modem->x > 100000. || modem->y > 100000.) {
            valid = false;
            break;
         }
         g_key_file_set_double(kf, group, "x", modem->x);
         g_key_file_set_double(kf, group, "y", modem->y);
      }
   }
   gchar *out = valid ? g_key_file_to_data(kf, NULL, NULL) : NULL;
   g_key_file_unref(kf);
   return out;
}
bool rr_audio_route_document_parse(const char *text, rr_audio_route_document_t *out, char *error, size_t error_size) {
   if (error && error_size) {
      error[0] = 0;
   }
   if (!out || !text || !*text || strlen(text) > 131072) {
      return false;
   }
   GKeyFile *kf = g_key_file_new();
   GError *e = NULL;
   bool ok = false;
   char failed_group[96] = "";
   const char *failure_phase = "header or syntax";
   if (!g_key_file_load_from_data(kf, text, -1, G_KEY_FILE_NONE, &e)) {
      g_clear_error(&e);
      goto done;
   }
   gint version = g_key_file_get_integer(kf, "audio-routing", "version", &e);
   if (e) {
      g_clear_error(&e);
      goto done;
   }
   rr_audio_route_document_t *staged = g_new0(rr_audio_route_document_t, 1);
   rr_audio_route_document_init(staged);
   if (version == 6) {
      ok = document_keys_valid(kf, "audio-routing", true) && document_read_state(kf, "audio-routing", &staged->defaults);
      gsize count = 0;
      gchar **groups = g_key_file_get_groups(kf, &count);
      if (count > RR_AUDIO_ROUTE_MAX_RIGS + RR_AUDIO_ROUTE_MAX_MODEMS + RR_AUDIO_ROUTE_MAX_SINKS + RR_AUDIO_ROUTE_MAX_SINK_EDGES + RR_AUDIO_ROUTE_MAX_CAPTURES +
                     RR_AUDIO_ROUTE_MAX_CAPTURE_EDGES + RR_AUDIO_ROUTE_MAX_SDR_SLICES + RR_AUDIO_ROUTE_MAX_PAGES + RR_AUDIO_ROUTE_MAX_PAGE_BLOCKS +
                     RR_AUDIO_ROUTE_MAX_TRUNKS * (RR_AUDIO_ROUTE_TRUNK_MAX_CIRCUITS + 1u) + 1) {
         ok = false;
      }
      for (gsize i = 0; ok && i < count; i++) {
         const char *group = groups[i];
         g_strlcpy(failed_group, group, sizeof(failed_group));
         failure_phase = "section";
         if (!strcmp(group, "audio-routing")) {
            continue;
         }
         if (g_str_has_prefix(group, "trunk-wire.")) {
            gchar **parts = g_strsplit(group + 11, ".", 3);
            char *end0 = NULL, *end1 = NULL;
            guint64 ti = parts[0] && *parts[0] ? g_ascii_strtoull(parts[0], &end0, 10) : G_MAXUINT64;
            guint64 ci = parts[1] && *parts[1] ? g_ascii_strtoull(parts[1], &end1, 10) : G_MAXUINT64;
            if (!parts[0] || !parts[1] || parts[2] || !end0 || *end0 || !end1 || *end1 || ti >= RR_AUDIO_ROUTE_MAX_TRUNKS ||
                ci >= RR_AUDIO_ROUTE_TRUNK_MAX_CIRCUITS) {
               g_strfreev(parts);
               ok = false;
               break;
            }
            static const char *const keys[] = {"type", "role", "direction", "source", "destination", "source_pin", "destination_pin"};
            if (!document_group_keys(kf, group, keys, 7)) {
               g_strfreev(parts);
               ok = false;
               break;
            }
            gint type = g_key_file_get_integer(kf, group, "type", &e);
            gint role = e ? 0 : g_key_file_get_integer(kf, group, "role", &e);
            gint direction = e ? 0 : g_key_file_get_integer(kf, group, "direction", &e);
            gchar *source = e ? NULL : g_key_file_get_string(kf, group, "source", &e);
            gchar *destination = e ? NULL : g_key_file_get_string(kf, group, "destination", &e);
            gint source_pin = e ? 0 : g_key_file_get_integer(kf, group, "source_pin", &e);
            gint destination_pin = e ? 0 : g_key_file_get_integer(kf, group, "destination_pin", &e);
            if (e || type < 1 || type > 7 || role < 0 || role > 2 || direction < 1 || direction > 2 || !source || !destination || strlen(source) >= 128 ||
                strlen(destination) >= 128 || source_pin < 0 || destination_pin < 0 || source_pin > 63 || destination_pin > 63) {
               ok = false;
            } else {
               rr_audio_route_trunk_t *t = &staged->trunks[(unsigned)ti];
               rr_audio_route_trunk_circuit_t *ch = &t->channel[(unsigned)ci];
               *ch = (rr_audio_route_trunk_circuit_t){.type = (unsigned)type,
                                                      .role = (unsigned)role,
                                                      .direction = (unsigned)direction,
                                                      .source_pin = (unsigned)source_pin,
                                                      .destination_pin = (unsigned)destination_pin};
               g_strlcpy(ch->source, source, sizeof(ch->source));
               g_strlcpy(ch->destination, destination, sizeof(ch->destination));
               t->circuits = MAX(t->circuits, (unsigned)ci + 1);
            }
            g_free(source);
            g_free(destination);
            g_clear_error(&e);
            g_strfreev(parts);
            continue;
         }
         if (g_str_has_prefix(group, "trunk.")) {
            unsigned index = 0;
            if (!document_group_index(group, "trunk.", RR_AUDIO_ROUTE_MAX_TRUNKS, &index)) {
               ok = false;
               break;
            }
            static const char *const keys[] = {"id", "page0", "page1", "x0", "y0", "x1", "y1", "label"};
            /* The label was added after v5 trunks shipped. Older saved
             * trunks have seven keys; preserve them rather than rejecting
             * the entire live graph on startup. */
            const gboolean has_label = g_key_file_has_key(kf, group, "label", NULL);
            if (!document_group_keys(kf, group, keys, has_label ? G_N_ELEMENTS(keys) : G_N_ELEMENTS(keys) - 1)) {
               ok = false;
               break;
            }
            gchar *id = g_key_file_get_string(kf, group, "id", &e);
            gchar *label = g_key_file_has_key(kf, group, "label", NULL)
                               ? g_key_file_get_string(kf, group, "label", &e) : NULL;
            gint page0 = e ? 0 : g_key_file_get_integer(kf, group, "page0", &e);
            gint page1 = e ? 0 : g_key_file_get_integer(kf, group, "page1", &e);
            double x0 = e ? 0 : g_key_file_get_double(kf, group, "x0", &e);
            double y0 = e ? 0 : g_key_file_get_double(kf, group, "y0", &e);
            double x1 = e ? 0 : g_key_file_get_double(kf, group, "x1", &e);
            double y1 = e ? 0 : g_key_file_get_double(kf, group, "y1", &e);
            const char *reason = NULL;
            if (e)
               reason = e->message;
            else if (!id || !*id || strlen(id) >= 64)
               reason = "missing, empty or oversized trunk id";
            else if (label && !audio_trunk_label_valid(label))
               reason = "invalid trunk label (UTF-8, length or control characters)";
            else if (page0 < 1 || page1 < 1)
               reason = "invalid trunk page0/page1";
            else if (!isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1) ||
                     x0 < 0 || y0 < 0 || x1 < 0 || y1 < 0 ||
                     x0 > 100000 || y0 > 100000 || x1 > 100000 || y1 > 100000)
               reason = "invalid trunk x0/y0/x1/y1 coordinates";
            if (reason) {
               if (error && error_size)
                  g_snprintf(error, error_size, "Invalid PCM graph (section: %s: %s)", group, reason);
               ok = false;
            } else {
               rr_audio_route_trunk_t *t = &staged->trunks[index];
               g_strlcpy(t->id, id, sizeof(t->id));
               if (label) g_strlcpy(t->label, label, sizeof(t->label));
               t->page[0] = (unsigned)page0;
               t->page[1] = (unsigned)page1;
               t->x[0] = x0;
               t->y[0] = y0;
               t->x[1] = x1;
               t->y[1] = y1;
               staged->trunk_count = MAX(staged->trunk_count, index + 1);
            }
            g_free(label);
            g_free(id);
            g_clear_error(&e);
            continue;
         }
         if (g_str_has_prefix(group, "page.")) {
            unsigned id = 0;
            if (!document_group_index(group, "page.", UINT_MAX, &id) || !id || staged->page_count >= RR_AUDIO_ROUTE_MAX_PAGES) {
               ok = false;
               break;
            }
            static const char *const keys[] = {"title", "description"};
            if (!document_group_keys(kf, group, keys, 2)) {
               ok = false;
               break;
            }
            gchar *title = g_key_file_get_string(kf, group, "title", &e);
            gchar *description = e ? NULL : g_key_file_get_string(kf, group, "description", &e);
            if (e || !document_page_text_valid(title, 80) || !document_page_text_valid(description, 256)) {
               ok = false;
            } else {
               unsigned index = id == 1 ? 0 : staged->page_count++;
               rr_audio_route_page_t *page = &staged->pages[index];
               *page = (rr_audio_route_page_t){.id = id};
               g_strlcpy(page->title, title, sizeof(page->title));
               g_strlcpy(page->description, description, sizeof(page->description));
            }
            g_free(title);
            g_free(description);
            g_clear_error(&e);
            continue;
         }
         if (g_str_has_prefix(group, "placement.")) {
            unsigned index = 0;
            if (!document_group_index(group, "placement.", RR_AUDIO_ROUTE_MAX_PAGE_BLOCKS, &index)) {
               ok = false;
               break;
            }
            static const char *const keys[] = {"block", "page"};
            if (!document_group_keys(kf, group, keys, 2)) {
               ok = false;
               break;
            }
            gchar *block = g_key_file_get_string(kf, group, "block", &e);
            gint page = e ? 0 : g_key_file_get_integer(kf, group, "page", &e);
            if (e || !block || !*block || strlen(block) >= 128 || page < 1) {
               ok = false;
            } else {
               rr_audio_route_page_block_t *p = &staged->page_blocks[index];
               g_strlcpy(p->block_id, block, sizeof(p->block_id));
               p->page_id = (unsigned)page;
               staged->page_block_count = MAX(staged->page_block_count, index + 1);
            }
            g_free(block);
            g_clear_error(&e);
            continue;
         }
         if (g_str_has_prefix(group, "sdr.")) {
            unsigned index = 0;
            if (!document_group_index(group, "sdr.", RR_AUDIO_ROUTE_MAX_SDR_SLICES, &index)) {
               ok = false;
               break;
            }
            gchar *name = g_key_file_get_string(kf, group, "name", &e);
            rr_audio_route_sdr_t *slice = NULL;
            if (!e && document_sdr_name_valid(name) && !rr_audio_route_document_sdr(staged, name, false)) {
               slice = rr_audio_route_document_sdr(staged, name, true);
            }
            if (!slice) {
               ok = false;
            }
            static const char *const allowed[] = {
               "name", "edge0", "edge1", "edge2", "x0", "y0", "x1", "y1", "x2", "y2", "x3", "y3", "frequency_source_rig", "mode_source_rig"};
            if (ok) {
               gsize key_count = 0;
               gchar **keys = g_key_file_get_keys(kf, group, &key_count, &e);
               if (e || key_count < 4 || key_count > G_N_ELEMENTS(allowed)) {
                  ok = false;
               }
               for (gsize j = 0; ok && j < key_count; j++) {
                  bool found = false;
                  for (guint k = 0; k < G_N_ELEMENTS(allowed); k++) {
                     if (!strcmp(keys[j], allowed[k])) {
                        found = true;
                        break;
                     }
                  }
                  if (!found) {
                     ok = false;
                  }
               }
               g_strfreev(keys);
               g_clear_error(&e);
            }
            if (ok && g_key_file_has_key(kf, group, "frequency_source_rig", NULL)) {
               gchar *uuid = g_key_file_get_string(kf, group, "frequency_source_rig", &e);
               if (e || !document_uuid_valid(uuid)) {
                  ok = false;
               } else {
                  g_strlcpy(slice->frequency_source_rig, uuid, sizeof(slice->frequency_source_rig));
               }
               g_free(uuid);
               g_clear_error(&e);
            }
            if (ok && g_key_file_has_key(kf, group, "mode_source_rig", NULL)) {
               gchar *uuid = g_key_file_get_string(kf, group, "mode_source_rig", &e);
               if (e || !document_uuid_valid(uuid)) {
                  ok = false;
               } else {
                  g_strlcpy(slice->mode_source_rig, uuid, sizeof(slice->mode_source_rig));
               }
               g_free(uuid);
               g_clear_error(&e);
            }
            for (unsigned edge = 0; ok && edge < 3; edge++) {
               char key[16];
               g_snprintf(key, sizeof(key), "edge%u", edge);
               slice->edges[edge] = g_key_file_get_boolean(kf, group, key, &e);
               if (e) {
                  g_clear_error(&e);
                  ok = false;
               }
            }
            for (unsigned node = 0; ok && node < RR_AUDIO_ROUTE_SDR_BLOCKS; node++) {
               char xkey[16], ykey[16];
               g_snprintf(xkey, sizeof(xkey), "x%u", node);
               g_snprintf(ykey, sizeof(ykey), "y%u", node);
               gboolean has_x = g_key_file_has_key(kf, group, xkey, NULL);
               gboolean has_y = g_key_file_has_key(kf, group, ykey, NULL);
               if (has_x != has_y) {
                  ok = false;
                  break;
               }
               if (!has_x) {
                  continue;
               }
               double x = g_key_file_get_double(kf, group, xkey, &e);
               double y = e ? 0 : g_key_file_get_double(kf, group, ykey, &e);
               if (e || !isfinite(x) || !isfinite(y) || x < 0 || y < 0 || x > 100000 || y > 100000) {
                  g_clear_error(&e);
                  ok = false;
                  break;
               }
               slice->x[node] = x;
               slice->y[node] = y;
               slice->placed[node] = true;
            }
            g_free(name);
            continue;
         }
         if (g_str_has_prefix(group, "capture.")) {
            unsigned index = 0;
            static const char *const keys[] = {"name", "rate", "channels", "x", "y", "sink_ref", "virtual_slot"};
            const bool has_ref = g_key_file_has_key(kf, group, "sink_ref", NULL);
            const bool has_virtual = g_key_file_has_key(kf, group, "virtual_slot", NULL);
            if (!document_group_index(group, "capture.", RR_AUDIO_ROUTE_MAX_CAPTURES, &index) ||
                (has_virtual && !has_ref) ||
                !document_group_keys(kf, group, keys, 5u + (has_ref ? 1u : 0u) + (has_virtual ? 1u : 0u))) {
               ok = false;
               break;
            }
            rr_audio_route_capture_node_t *node = &staged->captures[index];
            gchar *name = g_key_file_get_string(kf, group, "name", &e);
            gint rate = 0, channels = 0;
            double x = 0., y = 0.;
            if (!e) {
               rate = g_key_file_get_integer(kf, group, "rate", &e);
            }
            if (!e) {
               channels = g_key_file_get_integer(kf, group, "channels", &e);
            }
            if (!e) {
               x = g_key_file_get_double(kf, group, "x", &e);
            }
            if (!e) {
               y = g_key_file_get_double(kf, group, "y", &e);
            }
            gint sink_ref = 0, virtual_slot = 0;
            if (!e && has_ref)
               sink_ref = g_key_file_get_integer(kf, group, "sink_ref", &e);
            if (!e && has_virtual)
               virtual_slot = g_key_file_get_integer(kf, group, "virtual_slot", &e);
            if (!e && name && strlen(name) < sizeof(node->name) && rate >= 0 && channels >= 0 &&
                sink_ref >= 0 && virtual_slot >= 0 && virtual_slot <= (int)RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES) {
               g_strlcpy(node->name, name, sizeof(node->name));
               node->sample_rate_hz = (unsigned)rate;
               node->channels = (unsigned)channels;
               node->sink_ref = (unsigned)sink_ref;
               node->virtual_slot = (unsigned)virtual_slot;
               node->x = x;
               node->y = y;
               staged->capture_count = MAX(staged->capture_count, index + 1);
            } else {
               ok = false;
            }
            g_free(name);
            g_clear_error(&e);
            continue;
         }
         if (g_str_has_prefix(group, "capture-edge.")) {
            unsigned index = 0;
            static const char *const keys[] = {"capture_index", "source_channel", "rig_uuid", "target_channel", "gain_percent"};
            if (!document_group_index(group, "capture-edge.", RR_AUDIO_ROUTE_MAX_CAPTURE_EDGES, &index) ||
                !document_group_keys(kf, group, keys, G_N_ELEMENTS(keys))) {
               ok = false;
               break;
            }
            rr_audio_route_capture_edge_t *edge = &staged->capture_edges[index];
            gint src = -1, lane = -1, dst = -1, gain = -1;
            gchar *uuid = NULL;
            src = g_key_file_get_integer(kf, group, "capture_index", &e);
            if (!e) {
               lane = g_key_file_get_integer(kf, group, "source_channel", &e);
            }
            if (!e) {
               uuid = g_key_file_get_string(kf, group, "rig_uuid", &e);
            }
            if (!e) {
               dst = g_key_file_get_integer(kf, group, "target_channel", &e);
            }
            if (!e) {
               gain = g_key_file_get_integer(kf, group, "gain_percent", &e);
            }
            if (!e && src >= 0 && lane >= 0 && dst >= 0 && gain >= 0 && document_uuid_valid(uuid)) {
               edge->capture_index = (unsigned)src;
               edge->source_channel = (unsigned)lane;
               edge->target_channel = (unsigned)dst;
               edge->gain_percent = (unsigned)gain;
               g_strlcpy(edge->rig_uuid, uuid, sizeof(edge->rig_uuid));
               staged->capture_edge_count = MAX(staged->capture_edge_count, index + 1);
            } else {
               ok = false;
            }
            g_free(uuid);
            g_clear_error(&e);
            continue;
         }
         if (g_str_has_prefix(group, "sink.")) {
            unsigned index = 0;
            static const char *const keys[] = {"name", "rate", "channels", "x", "y"};
            if (!document_group_index(group, "sink.", RR_AUDIO_ROUTE_MAX_SINKS, &index) || !document_group_keys(kf, group, keys, G_N_ELEMENTS(keys))) {
               ok = false;
               break;
            }
            rr_audio_route_sink_node_t *node = &staged->sinks[index];
            gchar *name = g_key_file_get_string(kf, group, "name", &e);
            gint rate = 0, channels = 0;
            double x = 0, y = 0;
            if (!e) {
               rate = g_key_file_get_integer(kf, group, "rate", &e);
            }
            if (!e) {
               channels = g_key_file_get_integer(kf, group, "channels", &e);
            }
            if (!e) {
               x = g_key_file_get_double(kf, group, "x", &e);
            }
            if (!e) {
               y = g_key_file_get_double(kf, group, "y", &e);
            }
            if (!e && name && strlen(name) < sizeof(node->name) && rate > 0 && channels > 0) {
               g_strlcpy(node->name, name, sizeof(node->name));
               node->sample_rate_hz = (unsigned)rate;
               node->channels = (unsigned)channels;
               node->x = x;
               node->y = y;
               staged->sink_count = MAX(staged->sink_count, index + 1);
            } else {
               ok = false;
            }
            g_free(name);
            g_clear_error(&e);
            continue;
         }
         if (g_str_has_prefix(group, "sink-edge.")) {
            unsigned index = 0;
            static const char *const keys[] = {"rig_uuid", "source_channel", "sink_index", "sink_channel", "gain_percent"};
            if (!document_group_index(group, "sink-edge.", RR_AUDIO_ROUTE_MAX_SINK_EDGES, &index) ||
                !document_group_keys(kf, group, keys, G_N_ELEMENTS(keys))) {
               ok = false;
               break;
            }
            rr_audio_route_sink_edge_t *edge = &staged->sink_edges[index];
            gchar *uuid = g_key_file_get_string(kf, group, "rig_uuid", &e);
            gint source = -1, sink = -1, channel = -1, gain = -1;
            if (!e) {
               source = g_key_file_get_integer(kf, group, "source_channel", &e);
            }
            if (!e) {
               sink = g_key_file_get_integer(kf, group, "sink_index", &e);
            }
            if (!e) {
               channel = g_key_file_get_integer(kf, group, "sink_channel", &e);
            }
            if (!e) {
               gain = g_key_file_get_integer(kf, group, "gain_percent", &e);
            }
            if (!e && document_uuid_valid(uuid) && source >= 0 && sink >= 0 && channel >= 0 && gain >= 0) {
               g_strlcpy(edge->rig_uuid, uuid, sizeof(edge->rig_uuid));
               edge->source_channel = (unsigned)source;
               edge->sink_index = (unsigned)sink;
               edge->sink_channel = (unsigned)channel;
               edge->gain_percent = (unsigned)gain;
               staged->sink_edge_count = MAX(staged->sink_edge_count, index + 1);
            } else {
               ok = false;
            }
            g_free(uuid);
            g_clear_error(&e);
            continue;
         }
         if (g_str_has_prefix(group, "modem.")) {
            const char *index = group + 6;
            char *end = NULL;
            guint64 ordinal = g_ascii_strtoull(index, &end, 10);
            if (end == index || *end || ordinal >= RR_AUDIO_ROUTE_MAX_MODEMS || staged->modem_count >= RR_AUDIO_ROUTE_MAX_MODEMS) {
               ok = false;
               break;
            }
            gsize key_count = 0;
            gchar **keys = g_key_file_get_keys(kf, group, &key_count, &e);
            const gboolean has_x = g_key_file_has_key(kf, group, "x", NULL);
            const gboolean has_y = g_key_file_has_key(kf, group, "y", NULL);
            const gboolean has_inherit = g_key_file_has_key(kf, group, "inherit_routing", NULL);
            const gboolean has_hq = g_key_file_has_key(kf, group, "hq_input", NULL);
            bool fields_valid = !e && has_x == has_y && key_count == (has_x ? 6u : 4u) + (has_inherit ? 1u : 0u) + (has_hq ? 1u : 0u);
            const char *allowed[] = {"rig_uuid", "name", "network", "playback", "inherit_routing", "hq_input", "x", "y"};
            for (gsize j = 0; fields_valid && j < key_count; j++) {
               bool known = false;
               for (guint k = 0; k < G_N_ELEMENTS(allowed); k++) {
                  if (!strcmp(keys[j], allowed[k])) {
                     known = true;
                     break;
                  }
               }
               if (!known) {
                  fields_valid = false;
               }
            }
            g_strfreev(keys);
            if (!fields_valid) {
               g_clear_error(&e);
               ok = false;
               break;
            }
            gchar *uuid = g_key_file_get_string(kf, group, "rig_uuid", &e);
            gchar *name = NULL;
            gboolean network = FALSE, playback = FALSE, inherit = FALSE, hq = TRUE;
            double x = 0., y = 0.;
            if (!e) {
               name = g_key_file_get_string(kf, group, "name", &e);
            }
            if (!e) {
               network = g_key_file_get_boolean(kf, group, "network", &e);
            }
            if (!e) {
               playback = g_key_file_get_boolean(kf, group, "playback", &e);
            }
            if (!e && has_inherit) {
               inherit = g_key_file_get_boolean(kf, group, "inherit_routing", &e);
            }
            if (!e && has_hq) {
               hq = g_key_file_get_boolean(kf, group, "hq_input", &e);
            }
            if (!e && has_x) {
               x = g_key_file_get_double(kf, group, "x", &e);
            }
            if (!e && has_y) {
               y = g_key_file_get_double(kf, group, "y", &e);
            }
            rr_audio_route_modem_t *modem = NULL;
            if (!e && (!has_x || (isfinite(x) && isfinite(y) && x >= 0. && y >= 0. && x <= 100000. && y <= 100000.)) && document_uuid_valid(uuid) &&
                document_modem_name_valid(name) && !rr_audio_route_document_modem(staged, uuid, name, false)) {
               modem = rr_audio_route_document_modem(staged, uuid, name, true);
            }
            if (modem) {
               modem->network = network;
               modem->playback = playback;
               modem->hq_input = hq;
               modem->inherit_routing = inherit;
               modem->placed = has_x;
               modem->x = x;
               modem->y = y;
            } else {
               ok = false;
            }
            g_free(uuid);
            g_free(name);
            g_clear_error(&e);
            continue;
         }
         if (!g_str_has_prefix(group, "rig.") || !document_uuid_valid(group + 4) || !document_keys_valid(kf, group, false)) {
            ok = false;
            break;
         }
         rr_audio_route_rig_t *rig = rr_audio_route_document_ensure(staged, group + 4);
         if (!rig || !document_read_state(kf, group, &rig->state) || !document_read_device(kf, group, "capture_device", rig->capture_device) ||
             !document_read_device(kf, group, "playback_device", rig->playback_device) ||
             !document_read_endpoint(kf, group, "source_endpoint", rig->source_endpoint) ||
             !document_read_endpoint(kf, group, "sink_endpoint", rig->sink_endpoint)) {
            ok = false;
            break;
         }
         if (g_key_file_has_key(kf, group, "frequency_source_rig", NULL)) {
            gchar *source = g_key_file_get_string(kf, group, "frequency_source_rig", &e);
            if (e || !document_uuid_valid(source) || !strcmp(source, rig->uuid)) {
               ok = false;
            } else {
               g_strlcpy(rig->frequency_source_rig, source, sizeof(rig->frequency_source_rig));
            }
            g_free(source);
            g_clear_error(&e);
            if (!ok) {
               break;
            }
         }
         if (g_key_file_has_key(kf, group, "mode_source_rig", NULL)) {
            gchar *source = g_key_file_get_string(kf, group, "mode_source_rig", &e);
            if (e || !document_uuid_valid(source) || !strcmp(source, rig->uuid)) {
               ok = false;
            } else {
               g_strlcpy(rig->mode_source_rig, source, sizeof(rig->mode_source_rig));
            }
            g_free(source);
            g_clear_error(&e);
            if (!ok) {
               break;
            }
         }
         if (g_key_file_has_key(kf, group, "capture_channel", NULL)) {
            gint side = g_key_file_get_integer(kf, group, "capture_channel", &e);
            if (e || side < 0 || side > 1) {
               g_clear_error(&e);
               ok = false;
               break;
            }
            rig->capture_channel = (unsigned)side + 1;
         }
         const gboolean layout = g_key_file_has_key(kf, group, "playback_channels", NULL);
         const gboolean left = g_key_file_has_key(kf, group, "playback_left_channel", NULL);
         const gboolean right = g_key_file_has_key(kf, group, "playback_right_channel", NULL);
         if (left != layout || right != layout) {
            ok = false;
            break;
         }
         if (layout) {
            gint channels = g_key_file_get_integer(kf, group, "playback_channels", &e);
            gint channel_left = 0, channel_right = 0;
            if (!e) {
               channel_left = g_key_file_get_integer(kf, group, "playback_left_channel", &e);
            }
            if (!e) {
               channel_right = g_key_file_get_integer(kf, group, "playback_right_channel", &e);
            }
            if (e || (channels != 2 && channels != 4 && channels != 6 && channels != 8) || channel_left < 0 || channel_right < 0 || channel_left >= channels ||
                channel_right >= channels) {
               g_clear_error(&e);
               ok = false;
               break;
            }
            rig->playback_channels = (unsigned)channels;
            rig->playback_left_channel = (unsigned)channel_left;
            rig->playback_right_channel = (unsigned)channel_right;
         }
      }
      g_strfreev(groups);
      if (ok) {
         failure_phase = "cross-reference or page/cable validation";
         failed_group[0] = 0;
      }
      if (ok && g_key_file_has_key(kf, "audio-routing", "next-page-id", NULL)) {
         gint next = g_key_file_get_integer(kf, "audio-routing", "next-page-id", &e);
         if (e || next < 2) {
            ok = false;
         } else {
            staged->next_page_id = (unsigned)next;
         }
         g_clear_error(&e);
      }
      for (unsigned i = 0; ok && i < staged->page_count; i++) {
         if (!staged->pages[i].id) {
            ok = false;
            break;
         }
         for (unsigned j = 0; j < i; j++) {
            if (staged->pages[j].id == staged->pages[i].id) {
               ok = false;
            }
         }
         if (staged->pages[i].id >= staged->next_page_id) {
            staged->next_page_id = staged->pages[i].id + 1;
         }
      }
      for (unsigned i = 0; ok && i < staged->trunk_count; i++) {
         const rr_audio_route_trunk_t *t = &staged->trunks[i];
         if (!*t->id || !audio_trunk_label_valid(t->label) ||
             !rr_audio_route_page_valid(staged, t->page[0]) || !rr_audio_route_page_valid(staged, t->page[1])) {
            if (error && error_size)
               g_snprintf(error, error_size, "Invalid PCM graph (trunk %u: invalid id, label or page)", i);
            ok = false;
            break;
         }
         for (unsigned j = 0; j < i; j++) {
            if (!strcmp(t->id, staged->trunks[j].id)) {
               if (error && error_size)
                  g_snprintf(error, error_size, "Invalid PCM graph (trunk %u: duplicate id '%s')", i, t->id);
               ok = false;
               break;
            }
         }
         for (unsigned k = 0; ok && k < t->circuits; k++) {
            const rr_audio_route_trunk_circuit_t *ch = &t->channel[k];
            if (ch->direction < 1 || ch->direction > 2 || ch->type < 1 || ch->type > 7) {
               if (error && error_size)
                  g_snprintf(error, error_size, "Invalid PCM graph (trunk %u circuit %u: invalid direction or signal type)", i, k);
               ok = false;
               break;
            }
            const unsigned incoming = ch->direction == 1 ? 0u : 1u;
            const unsigned outgoing = 1u - incoming;
            /* Every physical cable terminates on its own page. The
             * unpainted peer link is the ONLY inter-page segment. */
            if (ch->source[0]) {
               const unsigned actual = rr_audio_route_page_of(staged, ch->source);
               if (actual != t->page[incoming]) {
                  if (error && error_size)
                     g_snprintf(error, error_size,
                                "Invalid PCM graph (trunk %u circuit %u: source '%s' on page %u, expected page %u)",
                                i, k, ch->source, actual, t->page[incoming]);
                  ok = false;
                  break;
               }
            }
            if (ch->destination[0]) {
               const unsigned actual = rr_audio_route_page_of(staged, ch->destination);
               if (actual != t->page[outgoing]) {
                  if (error && error_size)
                     g_snprintf(error, error_size,
                                "Invalid PCM graph (trunk %u circuit %u: destination '%s' on page %u, expected page %u)",
                                i, k, ch->destination, actual, t->page[outgoing]);
                  ok = false;
                  break;
               }
            }
         }
      }
      for (unsigned i = 0; ok && i < staged->page_block_count; i++) {
         rr_audio_route_page_block_t *p = &staged->page_blocks[i];
         if (!*p->block_id || !rr_audio_route_page_valid(staged, p->page_id)) {
            ok = false;
         }
         for (unsigned j = 0; j < i; j++) {
            if (!strcmp(p->block_id, staged->page_blocks[j].block_id)) {
               ok = false;
            }
         }
      }
      /* Migration for v5 documents with standalone speaker nodes: each
       * becomes a sound-card block unless already represented by a
       * bidirectional capture entry. The backing PCM sink stays unchanged.
       * Saved cables retain their old sink indices and remain executable. */
      if (ok) {
         for (unsigned s = 0; s < staged->sink_count; s++) {
            bool attached = false;
            for (unsigned i = 0; i < staged->capture_count; i++) {
               if (staged->captures[i].sink_ref == s + 1) {
                  attached = true;
               }
            }
            if (!attached) {
               if (staged->capture_count >= RR_AUDIO_ROUTE_MAX_CAPTURES) {
                  ok = false;
                  break;
               }
               rr_audio_route_capture_node_t *node = &staged->captures[staged->capture_count++];
               node->sink_ref = s + 1;
               node->x = staged->sinks[s].x;
               node->y = staged->sinks[s].y;
            }
         }
      }
      if (ok) {
         for (unsigned i = 0; i < staged->sink_count; i++) {
            if (!document_sink_node_valid(&staged->sinks[i])) {
               ok = false;
               break;
            }
            for (unsigned j = 0; j < i; j++) {
               if (!strcmp(staged->sinks[i].name, staged->sinks[j].name)) {
                  ok = false;
                  break;
               }
            }
            if (!ok) {
               break;
            }
         }
         for (unsigned i = 0; i < staged->sink_edge_count && ok; i++) {
            const rr_audio_route_sink_edge_t *edge = &staged->sink_edges[i];
            if (!document_sink_edge_valid(staged, edge)) {
               ok = false;
               break;
            }
            for (unsigned j = 0; j < i; j++) {
               const rr_audio_route_sink_edge_t *prior = &staged->sink_edges[j];
               if (!strcmp(edge->rig_uuid, prior->rig_uuid) && edge->source_channel == prior->source_channel && edge->sink_index == prior->sink_index &&
                   edge->sink_channel == prior->sink_channel) {
                  ok = false;
                  break;
               }
            }
         }
      }
      if (ok) {
         for (unsigned i = 0; i < staged->capture_count && ok; i++) {
            if (!document_capture_node_valid(staged, &staged->captures[i])) {
               ok = false;
               break;
            }
            for (unsigned j = 0; j < i; j++) {
               if ((staged->captures[i].name[0] && !strcmp(staged->captures[i].name, staged->captures[j].name)) ||
                   (staged->captures[i].sink_ref && staged->captures[i].sink_ref == staged->captures[j].sink_ref)) {
                  ok = false;
               }
            }
         }
         for (unsigned i = 0; i < staged->capture_edge_count && ok; i++) {
            const rr_audio_route_capture_edge_t *edge = &staged->capture_edges[i];
            if (!document_capture_edge_valid(staged, edge)) {
               ok = false;
               break;
            }
            for (unsigned j = 0; j < i; j++) {
               const rr_audio_route_capture_edge_t *old = &staged->capture_edges[j];
               if (edge->capture_index == old->capture_index && edge->source_channel == old->source_channel &&
                   !g_ascii_strcasecmp(edge->rig_uuid, old->rig_uuid) && edge->target_channel == old->target_channel) {
                  ok = false;
               }
            }
         }
      }
      if (ok) {
         for (unsigned i = 0; ok && i < staged->rig_count; i++) {
            rr_audio_route_rig_t *rig = &staged->rigs[i];
            char group[80];
            g_snprintf(group, sizeof(group), "rig.%s", rig->uuid);
            for (unsigned p = 0; p < RR_AUDIO_ROUTE_RIG_BLOCKS; p++) {
               char xkey[24], ykey[24];
               g_snprintf(xkey, sizeof(xkey), "x%u", p);
               g_snprintf(ykey, sizeof(ykey), "y%u", p);
               gboolean x = g_key_file_has_key(kf, group, xkey, NULL);
               gboolean y = g_key_file_has_key(kf, group, ykey, NULL);
               if (x != y) {
                  ok = false;
                  break;
               }
               if (!x) {
                  continue;
               }
               rig->x[p] = g_key_file_get_double(kf, group, xkey, &e);
               if (!e) {
                  rig->y[p] = g_key_file_get_double(kf, group, ykey, &e);
               }
               if (e || !isfinite(rig->x[p]) || !isfinite(rig->y[p]) || rig->x[p] < 0. || rig->y[p] < 0. || rig->x[p] > 100000. || rig->y[p] > 100000.) {
                  g_clear_error(&e);
                  ok = false;
                  break;
               }
               rig->placed[p] = true;
            }
         }
      }
   }
   if (ok && !document_vfo_controls_acyclic(staged)) {
      ok = false;
   }
   if (ok) {
      *out = *staged;
   }
   g_free(staged);
done:
   if (!ok && error && error_size && !error[0]) {
      g_snprintf(error, error_size, "Invalid PCM graph (%s%s%s)",
         failure_phase, failed_group[0] ? ": " : "", failed_group);
   }
   g_key_file_unref(kf);
   return ok;
}

/* There is one scratch buffer per PCM callback thread. No static shared PCM
 * buffer, and both branches can be processed without overwriting source. */
static void scratch_free(gpointer ptr) {
   if (ptr) {
      g_byte_array_unref(ptr);
   }
}
static GPrivate scratch = G_PRIVATE_INIT(scratch_free);
const void *rr_audio_route_pcm_gain(const void *pcm, size_t bytes, unsigned gain_percent) {
   if (!pcm || gain_percent > 200 || (bytes & 1u)) {
      return NULL;
   }
   if (gain_percent == 100 || !bytes) {
      return pcm;
   }
   GByteArray *buffer = g_private_get(&scratch);
   if (!buffer) {
      buffer = g_byte_array_new();
      g_private_set(&scratch, buffer);
   }
   if (!buffer) {
      return NULL;
   }
   g_byte_array_set_size(buffer, bytes);
   const int16_t *src = pcm;
   int16_t *dst = (int16_t *)buffer->data;
   for (size_t i = 0; i < bytes / sizeof(int16_t); i++) {
      int32_t value = (int32_t)src[i] * (int32_t)gain_percent / 100;
      dst[i] = (int16_t)CLAMP(value, -32768, 32767);
   }
   return buffer->data;
}
