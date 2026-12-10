//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#include <rrclient/audio.graph.h>
#include <rrclient/signal.gate.h>
#include <string.h>
typedef struct {
   char id[64];
   rr_ag_node_type_t type;
   rr_ag_input_policy_t input_policy;
   rr_ag_health_t health;
   char route;
   guint32 pcm_input_rate_hz, pcm_output_rate_hz;
} rr_ag_node_t;
typedef struct {
   guint src, dst;
   rr_ag_link_type_t type;
   guint8 channels; /* source mask for existing graph consumers */
   guint8 src_channels, dst_channels, control_pin;
} rr_ag_edge_t;
struct rr_audio_graph {
   GArray *nodes, *edges;
   GArray *typed_ports, *typed_wires;
   guint64 next_typed_wire_id;
};
static gint lookup(const rr_audio_graph_t *g, const char *id) {
   if (!g || !id) {
      return -1;
   }

   for (guint i = 0; i < g->nodes->len; i++) {
      const rr_ag_node_t *n = &g_array_index(g->nodes, rr_ag_node_t, i);

      if (!strcmp(n->id, id)) {
         return (gint)i;
      }
   }

   return -1;
}

const char *rr_audio_graph_listen_bus(unsigned downstream_rate_hz, const char *requested_mixer) {
   if (!requested_mixer || !downstream_rate_hz || (downstream_rate_hz > 16000 && downstream_rate_hz != 44100 && downstream_rate_hz != 48000)) {
      return NULL;
   }
   const gboolean hq = downstream_rate_hz > 16000;
   if (hq) {
      return strcmp(requested_mixer, "hq.mix") ? NULL : "hq.mix";
   }
   if (!strcmp(requested_mixer, "rx.mix") || !strcmp(requested_mixer, "hq.mix")) {
      return "rx.mix"; /* existing rx16.resample -> HQ output */
   }
   return NULL;
}

rr_audio_graph_t *rr_audio_graph_new(void) {
   rr_audio_graph_t *g = g_new0(rr_audio_graph_t, 1);
   g->nodes = g_array_new(FALSE, FALSE, sizeof(rr_ag_node_t));
   g->edges = g_array_new(FALSE, FALSE, sizeof(rr_ag_edge_t));
   g->typed_ports = g_array_new(FALSE, FALSE, sizeof(rr_ag_view_port_t));
   g->typed_wires = g_array_new(FALSE, FALSE, sizeof(rr_ag_view_typed_wire_t));
   g->next_typed_wire_id = 1;

   return g;
}

void rr_audio_graph_free(rr_audio_graph_t *g) {
   if (!g) {
      return;
   }
   g_array_unref(g->nodes);
   g_array_unref(g->edges);
   g_array_unref(g->typed_ports);
   g_array_unref(g->typed_wires);
   g_free(g);
}

bool rr_audio_graph_add_node(rr_audio_graph_t *g, const char *id, rr_ag_node_type_t type) {
   if (!g || !id || !*id || strlen(id) >= 64 || type > RR_AG_SINK || lookup(g, id) >= 0 || g->nodes->len >= RR_AUDIO_GRAPH_MAX_NODES) {
      return false;
   }
   rr_ag_node_t n = {.type = type, .health = RR_AG_STOPPED, .input_policy = type == RR_AG_MIXER ? RR_AG_INPUT_MIX : RR_AG_INPUT_SINGLE};
   g_strlcpy(n.id, id, sizeof(n.id));
   g_array_append_val(g->nodes, n);

   return true;
}

static bool graph_reaches(const rr_audio_graph_t *g, guint start, guint target);
static gint typed_port_lookup(const rr_audio_graph_t *g, guint32 node, guint32 socket) {
   for (guint i = 0; i < g->typed_ports->len; i++) {
      const rr_ag_view_port_t *port = &g_array_index(g->typed_ports, rr_ag_view_port_t, i);
      if (port->node == node && port->socket_id == socket)
         return (gint)i;
   }
   return -1;
}
bool rr_audio_graph_port_register_named(rr_audio_graph_t *g, const char *node,
                                        guint32 socket_id, guint32 signal_type,
                                        gboolean output, guint32 rate_hz,
                                        gboolean allow_mix, const char *label) {
   gint index = lookup(g, node);
   if (index < 0 || (label && (strlen(label) >= sizeof(((rr_ag_view_port_t *)0)->label) ||
                                  !g_utf8_validate(label, -1, NULL))) ||
       !socket_id || signal_type < RR_SIGNAL_BOOL ||
       signal_type > RR_SIGNAL_REAL || g->typed_ports->len >= RR_AUDIO_GRAPH_MAX_TYPED_PORTS ||
       typed_port_lookup(g, (guint)index, socket_id) >= 0 ||
       (rate_hz && (rate_hz < 8000 || rate_hz > 192000)) ||
       (signal_type != RR_SIGNAL_PCM && rate_hz) ||
       (output && g_array_index(g->nodes, rr_ag_node_t, (guint)index).type == RR_AG_SINK) ||
       (!output && g_array_index(g->nodes, rr_ag_node_t, (guint)index).type == RR_AG_SOURCE))
      return false;
   guint per_node = 0;
   for (guint i = 0; i < g->typed_ports->len; i++)
      if (g_array_index(g->typed_ports, rr_ag_view_port_t, i).node == (guint)index)
         per_node++;
   if (per_node >= RR_AUDIO_GRAPH_MAX_TYPED_PORTS_PER_NODE)
      return false;
   rr_ag_view_port_t port = {.node = (guint)index, .socket_id = socket_id,
      .signal_type = signal_type, .output = !!output,
      .rate_hz = rate_hz, .allow_mix = !!allow_mix};
   g_strlcpy(port.label, label ? label : "", sizeof(port.label));
   g_array_append_val(g->typed_ports, port);
   return true;
}
bool rr_audio_graph_port_register(rr_audio_graph_t *g, const char *node,
                                  guint32 socket_id, guint32 signal_type,
                                  gboolean output, guint32 rate_hz,
                                  gboolean allow_mix) {
   return rr_audio_graph_port_register_named(g, node, socket_id, signal_type,
                                             output, rate_hz, allow_mix, NULL);
}
bool rr_audio_graph_port_set_label(rr_audio_graph_t *g, const char *node,
                                   guint32 socket_id, const char *label) {
   gint index = lookup(g, node);
   if (index < 0 || !label || strlen(label) >= sizeof(((rr_ag_view_port_t *)0)->label) ||
       !g_utf8_validate(label, -1, NULL))
      return false;
   gint port = typed_port_lookup(g, (guint)index, socket_id);
   if (port < 0) return false;
   g_strlcpy(g_array_index(g->typed_ports, rr_ag_view_port_t, (guint)port).label,
             label, sizeof(((rr_ag_view_port_t *)0)->label));
   return true;
}
static gboolean typed_wire_id_used(const rr_audio_graph_t *g, guint64 id) {
   for (guint i = 0; i < g->typed_wires->len; i++)
      if (g_array_index(g->typed_wires, rr_ag_view_typed_wire_t, i).wire_id == id)
         return TRUE;
   return FALSE;
}
/* FNV-1a over fully qualified endpoint keys, not snapshot indices or labels. */
static guint64 typed_wire_namespace_id(const char *from, guint32 output,
                                       const char *to, guint32 input) {
   guint64 hash = G_GUINT64_CONSTANT(14695981039346656037);
   const char *parts[2] = {from, to};
   for (unsigned i = 0; i < 2; i++) {
      const unsigned char *bytes = (const unsigned char *)parts[i];
      do {
         hash ^= *bytes;
         hash *= G_GUINT64_CONSTANT(1099511628211);
      } while (*bytes++);
      guint32 socket = i ? input : output;
      for (unsigned k = 0; k < 4; k++) {
         hash ^= (socket >> (8 * k)) & 0xff;
         hash *= G_GUINT64_CONSTANT(1099511628211);
      }
   }
   return hash ? hash : 1;
}
bool rr_audio_graph_port_connect(rr_audio_graph_t *g,
                                 const char *source, guint32 source_socket,
                                 const char *destination, guint32 destination_socket,
                                 guint64 *wire_id) {
   gint a = lookup(g, source), b = lookup(g, destination);
   if (wire_id) *wire_id = 0;
   if (a < 0 || b < 0 || a == b || !g->next_typed_wire_id ||
       g->next_typed_wire_id == G_MAXUINT64 ||
       g->typed_wires->len >= RR_AUDIO_GRAPH_MAX_TYPED_WIRES)
      return false;
   gint x = typed_port_lookup(g, (guint)a, source_socket);
   gint y = typed_port_lookup(g, (guint)b, destination_socket);
   if (x < 0 || y < 0) return false;
   const rr_ag_view_port_t *src = &g_array_index(g->typed_ports, rr_ag_view_port_t, (guint)x);
   const rr_ag_view_port_t *dst = &g_array_index(g->typed_ports, rr_ag_view_port_t, (guint)y);
   if (!src->output || dst->output || src->signal_type != dst->signal_type ||
       (src->signal_type == RR_SIGNAL_PCM &&
        src->rate_hz && dst->rate_hz && src->rate_hz != dst->rate_hz))
      return false;
   for (guint i = 0; i < g->typed_wires->len; i++) {
      const rr_ag_view_typed_wire_t *w =
         &g_array_index(g->typed_wires, rr_ag_view_typed_wire_t, i);
      if (w->dst == (guint)b && w->destination_socket == destination_socket &&
          (!dst->allow_mix || (w->src == (guint)a && w->source_socket == source_socket)))
         return false;
   }
   /* A typed graph cannot silently build a feedback loop. */
   if (graph_reaches(g, (guint)b, (guint)a))
      return false;
   while (typed_wire_id_used(g, g->next_typed_wire_id) &&
          g->next_typed_wire_id < G_MAXUINT64 - 1)
      g->next_typed_wire_id++;
   if (typed_wire_id_used(g, g->next_typed_wire_id))
      return false;
   rr_ag_view_typed_wire_t edge = {
      .src = (guint)a, .dst = (guint)b,
      .source_socket = source_socket, .destination_socket = destination_socket,
      .signal_type = src->signal_type, .wire_id = g->next_typed_wire_id++
   };
   g_array_append_val(g->typed_wires, edge);
   if (wire_id) *wire_id = edge.wire_id;
   return true;
}
bool rr_audio_graph_port_disconnect(rr_audio_graph_t *g, guint64 wire_id) {
   if (!g || !wire_id) return false;
   for (guint i = 0; i < g->typed_wires->len; i++) {
      if (g_array_index(g->typed_wires, rr_ag_view_typed_wire_t, i).wire_id != wire_id)
         continue;
      g_array_remove_index(g->typed_wires, i);
      return true;
   }
   return false;
}
/* A host chooses its scheduler and validates each sink; a connection by
 * itself cannot authorize PTT, GPIO, filesystem or network operations. */
gsize rr_audio_graph_port_subscribers(const rr_audio_graph_t *g,
                                     const char *source, guint32 source_socket,
                                     guint32 signal_type) {
   if (!g || !source) return 0;
   gint index = lookup(g, source);
   if (index < 0) return 0;
   gint port_index = typed_port_lookup(g, (guint)index, source_socket);
   if (port_index < 0) return 0;
   const rr_ag_view_port_t *port =
      &g_array_index(g->typed_ports, rr_ag_view_port_t, (guint)port_index);
   if (!port->output || port->signal_type != signal_type) return 0;
   gsize count = 0;
   for (guint i = 0; i < g->typed_wires->len; i++) {
      const rr_ag_view_typed_wire_t *wire =
         &g_array_index(g->typed_wires, rr_ag_view_typed_wire_t, i);
      if (wire->src == (guint)index && wire->source_socket == source_socket &&
          wire->signal_type == signal_type) count++;
   }
   return count;
}

gsize rr_audio_graph_port_emit(const rr_audio_graph_t *g,
                              const char *source, guint32 source_socket,
                              guint32 signal_type, const void *payload,
                              gsize bytes, rr_audio_graph_typed_receive_fn receive,
                              void *user) {
   if (!g || !receive || !payload || !bytes ||
       signal_type < RR_SIGNAL_BOOL || signal_type > RR_SIGNAL_REAL)
      return 0;
   gint node = lookup(g, source);
   if (node < 0) return 0;
   gint p = typed_port_lookup(g, (guint)node, source_socket);
   if (p < 0) return 0;
   const rr_ag_view_port_t *port =
      &g_array_index(g->typed_ports, rr_ag_view_port_t, (guint)p);
   if (!port->output || port->signal_type != signal_type)
      return 0;
   gsize delivered = 0;
   for (guint i = 0; i < g->typed_wires->len; i++) {
      const rr_ag_view_typed_wire_t *wire =
         &g_array_index(g->typed_wires, rr_ag_view_typed_wire_t, i);
      if (wire->src != (guint)node || wire->source_socket != source_socket ||
          wire->signal_type != signal_type || wire->dst >= g->nodes->len)
         continue;
      const rr_ag_node_t *dst =
         &g_array_index(g->nodes, rr_ag_node_t, wire->dst);
      /* One backpressured/failed decoder must not starve the others on
       * the same RF or PCM fanout. Consumers own independent queues. */
      if (receive(dst->id, wire->destination_socket, signal_type,
                  payload, bytes, user)) {
         delivered++;
      }
   }
   return delivered;
}

bool rr_audio_graph_set_input_policy(rr_audio_graph_t *g, const char *id, rr_ag_input_policy_t policy) {
   gint index = lookup(g, id);
   if (index < 0 || policy < RR_AG_INPUT_SINGLE || policy > RR_AG_INPUT_MIX) {
      return false;
   }
   /* Producers declare policy before publishing any incoming edges. */
   for (guint i = 0; i < g->edges->len; i++) {
      if (g_array_index(g->edges, rr_ag_edge_t, i).dst == (guint)index) {
         return false;
      }
   }
   g_array_index(g->nodes, rr_ag_node_t, (guint)index).input_policy = policy;
   return true;
}

/* A bypass edge is a conditional alternative, not a feedback connection. Refuse cycles in the union of normal and fallback edges. */
static bool graph_reaches(const rr_audio_graph_t *g, guint start, guint target) {
   bool visited[RR_AUDIO_GRAPH_MAX_NODES] = {0};
   guint queue[RR_AUDIO_GRAPH_MAX_NODES], head = 0, tail = 0;
   queue[tail++] = start;
   visited[start] = true;
   while (head < tail) {
      guint current = queue[head++];

      if (current == target) {
         return true;
      }

      for (guint i = 0; i < g->edges->len; i++) {
         const rr_ag_edge_t *e = &g_array_index(g->edges, rr_ag_edge_t, i);
         if (e->src == current && !visited[e->dst]) {
            visited[e->dst] = true;
            queue[tail++] = e->dst;
         }
      }
      for (guint i = 0; i < g->typed_wires->len; i++) {
         const rr_ag_view_typed_wire_t *w =
            &g_array_index(g->typed_wires, rr_ag_view_typed_wire_t, i);
         if (w->src == current && !visited[w->dst]) {
            visited[w->dst] = true;
            queue[tail++] = w->dst;
         }
      }
   }
   return false;
}

/* Only PCM edges participate in rate-domain validation: numeric,
 * boolean and PTT control edges never cause audio resampling. */
static bool graph_pcm_edge(const rr_ag_edge_t *edge) {
   return edge->type == RR_AG_NORMAL || edge->type == RR_AG_BYPASS;
}
static bool graph_pcm_rate_valid(const rr_audio_graph_t *g) {
   guint count = g->nodes->len;
   guint8 converters[RR_AUDIO_GRAPH_MAX_NODES] = {0};
   for (guint n = 0; n < count; n++) {
      const rr_ag_node_t *node = &g_array_index(g->nodes, rr_ag_node_t, n);
      bool crossing = node->pcm_input_rate_hz && node->pcm_output_rate_hz && node->pcm_input_rate_hz != node->pcm_output_rate_hz;
      if (crossing && node->type != RR_AG_PROCESSOR) {
         return false;
      }
      converters[n] = crossing ? 1u : 0u;
   }
   for (guint i = 0; i < g->edges->len; i++) {
      const rr_ag_edge_t *edge = &g_array_index(g->edges, rr_ag_edge_t, i);
      if (!graph_pcm_edge(edge)) {
         continue;
      }
      const rr_ag_node_t *source = &g_array_index(g->nodes, rr_ag_node_t, edge->src);
      const rr_ag_node_t *dest = &g_array_index(g->nodes, rr_ag_node_t, edge->dst);
      if (source->pcm_output_rate_hz && dest->pcm_input_rate_hz && source->pcm_output_rate_hz != dest->pcm_input_rate_hz) {
         return false;
      }
   }
   /* The graph is already acyclic. Longest-path relaxation detects two
    * converters in series regardless of whether the link was added before
    * or after a node's PCM format was configured. */
   for (guint pass = 0; pass < count; pass++) {
      bool changed = false;
      for (guint i = 0; i < g->edges->len; i++) {
         const rr_ag_edge_t *edge = &g_array_index(g->edges, rr_ag_edge_t, i);
         if (!graph_pcm_edge(edge)) {
            continue;
         }
         const rr_ag_node_t *dest = &g_array_index(g->nodes, rr_ag_node_t, edge->dst);
         guint increment = dest->pcm_input_rate_hz && dest->pcm_output_rate_hz && dest->pcm_input_rate_hz != dest->pcm_output_rate_hz ? 1u : 0u;
         guint count_here = converters[edge->src] + increment;
         if (count_here > 1u) {
            return false;
         }
         if (count_here > converters[edge->dst]) {
            converters[edge->dst] = (guint8)count_here;
            changed = true;
         }
      }
      if (!changed) {
         break;
      }
   }
   return true;
}
bool rr_audio_graph_set_pcm_rates(rr_audio_graph_t *g, const char *id, guint32 input_rate_hz, guint32 output_rate_hz) {
   gint index = lookup(g, id);
   if (index < 0 || input_rate_hz > 192000u || output_rate_hz > 192000u || (input_rate_hz && input_rate_hz < 8000u) ||
       (output_rate_hz && output_rate_hz < 8000u)) {
      return false;
   }
   rr_ag_node_t *node = &g_array_index(g->nodes, rr_ag_node_t, (guint)index);
   if ((node->type == RR_AG_SOURCE && input_rate_hz) || (node->type == RR_AG_SINK && output_rate_hz)) {
      return false;
   }
   guint32 old_input = node->pcm_input_rate_hz;
   guint32 old_output = node->pcm_output_rate_hz;
   node->pcm_input_rate_hz = input_rate_hz;
   node->pcm_output_rate_hz = output_rate_hz;
   if (!graph_pcm_rate_valid(g)) {
      node->pcm_input_rate_hz = old_input;
      node->pcm_output_rate_hz = old_output;
      return false;
   }
   return true;
}
bool rr_audio_graph_add_port_link(rr_audio_graph_t *g, const char *src, const char *dst, rr_ag_link_type_t type, unsigned src_channels, unsigned dst_channels) {
   gint a = lookup(g, src), b = lookup(g, dst);

   if (a < 0 || b < 0 || a == b || type > RR_AG_CONTROL || !src_channels || !dst_channels || (src_channels & ~RR_AG_CHANNEL_STEREO) ||
       (dst_channels & ~RR_AG_CHANNEL_STEREO) || g->edges->len >= RR_AUDIO_GRAPH_MAX_LINKS) {
      return false;
   }
   const rr_ag_node_t *from = &g_array_index(g->nodes, rr_ag_node_t, (guint)a);
   const rr_ag_node_t *to = &g_array_index(g->nodes, rr_ag_node_t, (guint)b);

   if (from->type == RR_AG_SINK || to->type == RR_AG_SOURCE || graph_reaches(g, (guint)b, (guint)a)) {
      return false;
   }

   /* Stereo processors can take different L/R sources, but never two feeds to the same channel. Mixers remain the only freely mixed nodes. Coalesce disjoint
    * channel links from the same source for rendering. */
   for (guint i = 0; i < g->edges->len; i++) {
      rr_ag_edge_t *e = &g_array_index(g->edges, rr_ag_edge_t, i);

      if (e->dst != (guint)b || e->type != type) {
         continue;
      }
      gboolean stereo_processor = to->input_policy == RR_AG_INPUT_PER_CHANNEL;
      /* rig.sink exposes a logical modem audio patch alongside its real TX
       * transport feed. Both ultimately use the same encoder bus, so this
       * metadata edge is not a second physical audio input to the rig. */
      gboolean direct_modem_tx =
         type == RR_AG_NORMAL && !strcmp(to->id, "rig.sink") && g_str_has_prefix(from->id, "modem") && g_str_has_suffix(from->id, ".tx");

      /* rig.sink is a *view* over the one selected TX encoder bus:
       * tx.transport is the real media feed, while modem audio represents
       * separate TX mixer ingress. Allow these distinct edges to coexist,
       * but never relax the single-feed rule for ordinary sinks. */
      const rr_ag_node_t *prior = &g_array_index(g->nodes, rr_ag_node_t, e->src);
      gboolean transport_feed = type == RR_AG_NORMAL && !strcmp(to->id, "rig.sink") && !strcmp(from->id, "tx.transport");
      gboolean prior_transport = !strcmp(prior->id, "tx.transport");
      gboolean prior_modem = g_str_has_prefix(prior->id, "modem") && g_str_has_suffix(prior->id, ".tx");
      gboolean shared_tx_view = (direct_modem_tx && (prior_transport || prior_modem)) || (transport_feed && prior_modem);

      if (to->input_policy != RR_AG_INPUT_MIX && !stereo_processor && !shared_tx_view) {
         return false;
      }

      if (stereo_processor && (e->dst_channels & dst_channels)) {
         return false;
      }

      if (e->src == (guint)a && e->src_channels == src_channels && e->dst_channels == dst_channels) {
         return false;
      }
      if (!g_str_has_prefix(from->id, "soundboard.") && e->src == (guint)a && e->src_channels == e->dst_channels && src_channels == dst_channels) {
         if (e->channels & src_channels) {
            return false;
         }
         e->channels |= (guint8)src_channels;
         e->src_channels |= (guint8)src_channels;
         e->dst_channels |= (guint8)dst_channels;

         return true;
      }
   }

   rr_ag_edge_t e = {.src = (guint)a,
                     .dst = (guint)b,
                     .type = type,
                     .channels = (guint8)src_channels,
                     .src_channels = (guint8)src_channels,
                     .dst_channels = (guint8)dst_channels};
   g_array_append_val(g->edges, e);
   if (!graph_pcm_rate_valid(g)) {
      g_array_remove_index(g->edges, g->edges->len - 1);
      return false;
   }
   return true;
}

bool rr_audio_graph_add_numeric_link(rr_audio_graph_t *g, const char *source, const char *oscillator, unsigned input) {
   gint a = lookup(g, source), b = lookup(g, oscillator);
   if (a < 0 || b < 0 || a == b || input > 2 || g->edges->len >= 512 ||
       !(g_str_has_prefix(source, "control.") ||
         (g_str_has_prefix(source, "proc.utility.") && (g_str_has_prefix(oscillator, "proc.utility.") || g_str_has_prefix(oscillator, "meter.voltage.")))) ||
       !(g_str_has_prefix(oscillator, "osc.") || (g_str_has_prefix(oscillator, "soundboard.") && input == 0) ||
         (g_str_has_prefix(oscillator, "proc.utility.") && input == 0) || (g_str_has_prefix(oscillator, "meter.voltage.") && input == 0)) ||
       (g_array_index(g->nodes, rr_ag_node_t, (guint)a).type != RR_AG_SOURCE &&
        !(g_str_has_prefix(source, "proc.utility.") && g_array_index(g->nodes, rr_ag_node_t, (guint)a).type == RR_AG_PROCESSOR)) ||
       (g_array_index(g->nodes, rr_ag_node_t, (guint)b).type != RR_AG_SOURCE &&
        !(g_str_has_prefix(oscillator, "proc.utility.") && g_array_index(g->nodes, rr_ag_node_t, (guint)b).type == RR_AG_PROCESSOR) &&
        !(g_str_has_prefix(oscillator, "meter.voltage.") && g_array_index(g->nodes, rr_ag_node_t, (guint)b).type == RR_AG_SINK))) {
      return false;
   }
   for (guint i = 0; i < g->edges->len; i++) {
      const rr_ag_edge_t *edge = &g_array_index(g->edges, rr_ag_edge_t, i);
      if (edge->dst == (guint)b && edge->type == RR_AG_NUMBER && edge->control_pin == input) {
         return false;
      }
   }
   rr_ag_edge_t edge = {.src = (guint)a,
                        .dst = (guint)b,
                        .type = RR_AG_NUMBER,
                        .control_pin = (guint8)input,
                        .channels = RR_AG_CHANNEL_LEFT,
                        .src_channels = RR_AG_CHANNEL_LEFT,
                        .dst_channels = RR_AG_CHANNEL_LEFT};
   g_array_append_val(g->edges, edge);
   return true;
}

bool rr_audio_graph_add_channel_link(rr_audio_graph_t *g, const char *src, const char *dst, rr_ag_link_type_t type, unsigned channels) {
   return rr_audio_graph_add_port_link(g, src, dst, type, channels, channels);
}

bool rr_audio_graph_add_link(rr_audio_graph_t *g, const char *src, const char *dst, rr_ag_link_type_t type) {
   return rr_audio_graph_add_channel_link(g, src, dst, type, RR_AG_CHANNEL_STEREO);
}

bool rr_audio_graph_set_health(rr_audio_graph_t *g, const char *id, rr_ag_health_t health) {
   gint index = lookup(g, id);

   if (index < 0 || health > RR_AG_FAILED) {
      return false;
   }
   g_array_index(g->nodes, rr_ag_node_t, (guint)index).health = health;

   return true;
}

const char *rr_audio_graph_input(const rr_audio_graph_t *g, const char *dst) {
   gint index = lookup(g, dst);

   if (index < 0) {
      return NULL;
   }

   if (g_array_index(g->nodes, rr_ag_node_t, (guint)index).input_policy == RR_AG_INPUT_MIX) {
      return NULL; /* A mixer consumes multiple inputs; no single arbitration. */
   }
   const rr_ag_node_t *normal = NULL, *fallback = NULL;

   for (guint i = 0; i < g->edges->len; i++) {
      const rr_ag_edge_t *e = &g_array_index(g->edges, rr_ag_edge_t, i);

      if (e->dst != (guint)index) {
         continue;
      }
      const rr_ag_node_t *source = &g_array_index(g->nodes, rr_ag_node_t, e->src);

      if (e->type == RR_AG_NORMAL) {
         normal = source;
      } else {
         fallback = source;
      }
   }

   if (normal && normal->health != RR_AG_FAILED) {
      return normal->id;
   }

   if (normal && normal->health == RR_AG_FAILED && fallback && fallback->health == RR_AG_HEALTHY) {
      return fallback->id;
   }

   return NULL;
}

guint rr_audio_graph_node_count(const rr_audio_graph_t *g) {
   return g ? g->nodes->len : 0;
}

guint rr_audio_graph_link_count(const rr_audio_graph_t *g) {
   return g ? g->edges->len : 0;
}

/* One PCM-only origin collector shared by scripts, GTK archives and
 * clients of the public graph model. A root is a terminal producer in the
 * available snapshot, NOT necessarily the physical source of its samples. */
bool rr_audio_graph_snapshot_origins(const rr_audio_graph_snapshot_t *snap, const char *start, unsigned destination_channels, rr_ag_origins_t *out) {
   if (!snap || !start || !*start || !out || !destination_channels || (destination_channels & ~RR_AG_CHANNEL_STEREO) ||
       snap->node_count > RR_AUDIO_GRAPH_MAX_NODES || snap->link_count > RR_AUDIO_GRAPH_MAX_LINKS) {
      return false;
   }
   memset(out, 0, sizeof(*out));
   unsigned first = snap->node_count;
   for (unsigned i = 0; i < snap->node_count; i++) {
      if (!strcmp(snap->nodes[i].id, start)) {
         first = i;
         break;
      }
   }
   if (first == snap->node_count) {
      return false;
   }
   bool seen[RR_AUDIO_GRAPH_MAX_NODES] = {0};
   unsigned queue[RR_AUDIO_GRAPH_MAX_NODES], head = 0, tail = 0;
   queue[tail++] = first;
   seen[first] = true;
   while (head < tail) {
      unsigned at = queue[head++];
      for (unsigned e = 0; e < snap->link_count; e++) {
         const rr_ag_view_link_t *link = &snap->links[e];
         if ((link->kind != RR_AG_NORMAL && link->kind != RR_AG_BYPASS) || link->dst != at || link->src >= snap->node_count) {
            continue;
         }
         if (at == first) {
            unsigned mask = link->dst_channels ? link->dst_channels : link->channels;
            if (!(mask & destination_channels)) {
               continue;
            }
         }
         if (!seen[link->src]) {
            seen[link->src] = true;
            queue[tail++] = link->src; /* at most node_count unique indices */
         }
      }
      /* Typed PCM links also belong to the real ancestry. Other payload
       * types are not audio, regardless of their nodes' class or labels. */
      for (unsigned e = 0; e < snap->typed_wire_count &&
                           e < RR_AUDIO_GRAPH_MAX_TYPED_WIRES; e++) {
         const rr_ag_view_typed_wire_t *wire = &snap->typed_wires[e];
         if (wire->signal_type != RR_SIGNAL_PCM || wire->dst != at ||
             wire->src >= snap->node_count || seen[wire->src])
            continue;
         seen[wire->src] = true;
         queue[tail++] = wire->src;
      }
   }
   out->visited_nodes = tail;
   for (unsigned i = 0; i < snap->node_count; i++) {
      if (!seen[i]) {
         continue;
      }
      bool incoming = false;
      for (unsigned e = 0; e < snap->link_count; e++) {
         const rr_ag_view_link_t *link = &snap->links[e];
         if (link->dst != i || link->src >= snap->node_count || (link->kind != RR_AG_NORMAL && link->kind != RR_AG_BYPASS)) {
            continue;
         }
         if (i == first) {
            unsigned mask = link->dst_channels ? link->dst_channels : link->channels;
            if (!(mask & destination_channels)) {
               continue;
            }
         }
         incoming = true;
         break;
      }
      for (unsigned e = 0; !incoming && e < snap->typed_wire_count &&
                           e < RR_AUDIO_GRAPH_MAX_TYPED_WIRES; e++) {
         const rr_ag_view_typed_wire_t *wire = &snap->typed_wires[e];
         if (wire->signal_type == RR_SIGNAL_PCM && wire->dst == i &&
             wire->src < snap->node_count)
            incoming = true;
      }
      if (incoming) {
         continue;
      }
      if (snap->nodes[i].type != RR_AG_SOURCE) {
         out->unresolved_boundary = TRUE;
         continue;
      }
      /* Some sources are numeric-only control blocks. A control socket
       * is never an audio origin, even though both share a graph node. */
      bool has_pcm_output = false, has_control_output = false;
      for (unsigned e = 0; e < snap->link_count; e++) {
         const rr_ag_view_link_t *link = &snap->links[e];
         if (link->src != i) {
            continue;
         }
         if (link->kind == RR_AG_NORMAL || link->kind == RR_AG_BYPASS) {
            has_pcm_output = true;
         } else {
            has_control_output = true;
         }
      }
      for (unsigned e = 0; e < snap->typed_wire_count &&
                           e < RR_AUDIO_GRAPH_MAX_TYPED_WIRES; e++) {
         const rr_ag_view_typed_wire_t *wire = &snap->typed_wires[e];
         if (wire->src != i) continue;
         if (wire->signal_type == RR_SIGNAL_PCM)
            has_pcm_output = true;
         else
            has_control_output = true;
      }
      if (has_control_output && !has_pcm_output) {
         out->unresolved_boundary = TRUE;
         continue;
      }
      out->nodes[out->candidate_count++] = i;
   }
   out->status = out->unresolved_boundary    ? RR_AG_ORIGIN_UNKNOWN
                 : out->candidate_count > 1  ? RR_AG_ORIGIN_AMBIGUOUS
                 : out->candidate_count == 1 ? RR_AG_ORIGIN_SINGLE_CANDIDATE
                                             : RR_AG_ORIGIN_UNKNOWN;
   return true;
}

bool rr_audio_graph_snapshot(const rr_audio_graph_t *g, rr_audio_graph_snapshot_t *out) {
   if (!g || !out || g->nodes->len > RR_AUDIO_GRAPH_MAX_NODES || g->edges->len > RR_AUDIO_GRAPH_MAX_LINKS) {
      return false;
   }
   memset(out, 0, sizeof(*out));
   out->node_count = g->nodes->len;
   out->link_count = g->edges->len;
   out->typed_port_count = g->typed_ports->len;
   out->typed_wire_count = g->typed_wires->len;
   if (out->typed_port_count > RR_AUDIO_GRAPH_MAX_TYPED_PORTS ||
       out->typed_wire_count > RR_AUDIO_GRAPH_MAX_TYPED_WIRES)
      return false;
   if (g->typed_ports->len)
      memcpy(out->typed_ports, g->typed_ports->data,
             g->typed_ports->len * sizeof(rr_ag_view_port_t));
   if (g->typed_wires->len)
      memcpy(out->typed_wires, g->typed_wires->data,
             g->typed_wires->len * sizeof(rr_ag_view_typed_wire_t));

   for (guint i = 0; i < g->nodes->len; i++) {
      const rr_ag_node_t *n = &g_array_index(g->nodes, rr_ag_node_t, i);
      rr_ag_view_node_t *view = &out->nodes[i];
      g_strlcpy(view->id, n->id, sizeof(view->id));
      view->type = n->type;
      view->input_policy = n->input_policy;
      view->health = n->health;
      view->route = n->route;
      /* Keep the old view fields while exposing declared clock domains for
       * editors. Converters publish their input and downstream rate. */
      view->rate_hz = n->pcm_input_rate_hz ? n->pcm_input_rate_hz : n->pcm_output_rate_hz;
      view->resampling = n->pcm_input_rate_hz && n->pcm_output_rate_hz && n->pcm_input_rate_hz != n->pcm_output_rate_hz;
      view->downstream_rate_hz = view->resampling ? n->pcm_output_rate_hz : 0;
      view->rate_requested = view->rate_hz != 0;
   }

   for (guint i = 0; i < g->edges->len; i++) {
      const rr_ag_edge_t *e = &g_array_index(g->edges, rr_ag_edge_t, i);
      out->links[i] = (rr_ag_view_link_t){.src = e->src,
                                          .dst = e->dst,
                                          .kind = e->type,
                                          .channels = e->src_channels,
                                          .src_channels = e->src_channels,
                                          .dst_channels = e->dst_channels,
                                          .control_pin = e->control_pin};
   }

   return true;
}

/* Merge a self-contained PCM subgraph without making a separate runtime
 * graph for each rig. Validate the entire candidate and publish atomically.
 * This is the same headless topology type used by local Routing. */
bool rr_audio_graph_append_pcm_snapshot(rr_audio_graph_t *graph, const rr_audio_graph_snapshot_t *source, const char *namespace_id) {
   if (!graph || !source || !namespace_id || !*namespace_id ||
       source->node_count > RR_AUDIO_GRAPH_MAX_NODES || source->link_count > RR_AUDIO_GRAPH_MAX_LINKS ||
       source->typed_port_count > RR_AUDIO_GRAPH_MAX_TYPED_PORTS ||
       source->typed_wire_count > RR_AUDIO_GRAPH_MAX_TYPED_WIRES ||
       graph->nodes->len + source->node_count > RR_AUDIO_GRAPH_MAX_NODES ||
       graph->edges->len + source->link_count > RR_AUDIO_GRAPH_MAX_LINKS ||
       graph->typed_ports->len + source->typed_port_count > RR_AUDIO_GRAPH_MAX_TYPED_PORTS ||
       graph->typed_wires->len + source->typed_wire_count > RR_AUDIO_GRAPH_MAX_TYPED_WIRES) {
      return false;
   }
   rr_audio_graph_t *draft = rr_audio_graph_new();
   if (!draft)
      return false;
   if (graph->nodes->len)
      g_array_append_vals(draft->nodes, graph->nodes->data, graph->nodes->len);
   if (graph->edges->len)
      g_array_append_vals(draft->edges, graph->edges->data, graph->edges->len);
   if (graph->typed_ports->len)
      g_array_append_vals(draft->typed_ports, graph->typed_ports->data, graph->typed_ports->len);
   if (graph->typed_wires->len)
      g_array_append_vals(draft->typed_wires, graph->typed_wires->data, graph->typed_wires->len);
   draft->next_typed_wire_id = graph->next_typed_wire_id;
   char ids[RR_AUDIO_GRAPH_MAX_NODES][64];
   bool ok = true;
   for (unsigned i = 0; ok && i < source->node_count; i++) {
      const rr_ag_view_node_t *n = &source->nodes[i];
      int size = g_snprintf(ids[i], sizeof(ids[i]), "%s.%s", namespace_id, n->id);
      if (size <= 0 || size >= (int)sizeof(ids[i]) || n->type > RR_AG_SINK ||
          n->input_policy > RR_AG_INPUT_MIX || n->health > RR_AG_FAILED) {
         ok = false;
         break;
      }
      guint32 input_rate = n->type == RR_AG_SOURCE ? 0 : n->rate_hz;
      guint32 output_rate = n->type == RR_AG_SINK ? 0 : (n->downstream_rate_hz ? n->downstream_rate_hz : n->rate_hz);
      ok = rr_audio_graph_add_node(draft, ids[i], n->type) &&
           rr_audio_graph_set_input_policy(draft, ids[i], n->input_policy) &&
           rr_audio_graph_set_pcm_rates(draft, ids[i], input_rate, output_rate) &&
           rr_audio_graph_set_health(draft, ids[i], n->health);
      if (ok && n->route)
         ok = rr_audio_graph_set_route(draft, ids[i], n->route);
   }
   for (unsigned i = 0; ok && i < source->link_count; i++) {
      const rr_ag_view_link_t *e = &source->links[i];
      if (e->src >= source->node_count || e->dst >= source->node_count || e->kind > RR_AG_CONTROL) {
         ok = false;
         break;
      }
      /* Numeric controls have a separate typed property protocol.
       * Reject rather than silently converting them to PCM cables. */
      if (e->kind == RR_AG_NUMBER) {
         ok = false;
         break;
      }
      ok = rr_audio_graph_add_port_link(draft, ids[e->src], ids[e->dst], e->kind,
                                        e->src_channels ? e->src_channels : e->channels,
                                        e->dst_channels ? e->dst_channels : e->channels);
   }
   for (unsigned i = 0; ok && i < source->typed_port_count; i++) {
      const rr_ag_view_port_t *p = &source->typed_ports[i];
      ok = p->node < source->node_count &&
         rr_audio_graph_port_register_named(draft, ids[p->node], p->socket_id,
                                            p->signal_type, p->output,
                                            p->rate_hz, p->allow_mix, p->label);
   }
   for (unsigned i = 0; ok && i < source->typed_wire_count; i++) {
      const rr_ag_view_typed_wire_t *w = &source->typed_wires[i];
      ok = w->src < source->node_count && w->dst < source->node_count &&
         rr_audio_graph_port_connect(draft, ids[w->src], w->source_socket,
                                     ids[w->dst], w->destination_socket, NULL);
      if (ok) {
         rr_ag_view_typed_wire_t *attached =
            &g_array_index(draft->typed_wires, rr_ag_view_typed_wire_t,
                           draft->typed_wires->len - 1);
         guint64 stable_id = typed_wire_namespace_id(ids[w->src], w->source_socket,
                                                     ids[w->dst], w->destination_socket);
         ok = attached->signal_type == w->signal_type;
         for (guint j = 0; ok && j + 1 < draft->typed_wires->len; j++)
            if (g_array_index(draft->typed_wires, rr_ag_view_typed_wire_t, j).wire_id == stable_id)
               ok = false;
         if (ok)
            attached->wire_id = stable_id;
      }
   }
   if (ok) {
      GArray *old_nodes = graph->nodes, *old_edges = graph->edges;
      GArray *old_ports = graph->typed_ports, *old_wires = graph->typed_wires;
      graph->nodes = draft->nodes;
      graph->edges = draft->edges;
      graph->typed_ports = draft->typed_ports;
      graph->typed_wires = draft->typed_wires;
      graph->next_typed_wire_id = draft->next_typed_wire_id;
      draft->nodes = old_nodes;
      draft->edges = old_edges;
      draft->typed_ports = old_ports;
      draft->typed_wires = old_wires;
   }
   rr_audio_graph_free(draft);
   return ok;
}

bool rr_audio_graph_set_route(rr_audio_graph_t *g, const char *id, char route) {
   gint index = lookup(g, id);

   if (index < 0 || !strchr("LRSM", route)) {
      return false;
   }
   g_array_index(g->nodes, rr_ag_node_t, (guint)index).route = route;

   return true;
}

/* One canonical traversal for the client core, GTK provenance consumers and
 * RustyScript. Link types are explicit; no path implies transmit authority.
 * Results are value copies of indices in the supplied immutable snapshot. */
size_t rr_audio_graph_snapshot_walk(const rr_audio_graph_snapshot_t *snapshot, const char *start, bool upstream, unsigned max_depth, unsigned link_kind_mask,
                                    rr_ag_trace_visit_t *out, size_t capacity) {
   if (!snapshot || !start || !*start || !out || !capacity || snapshot->node_count > RR_AUDIO_GRAPH_MAX_NODES ||
       snapshot->link_count > RR_AUDIO_GRAPH_MAX_LINKS) {
      return 0;
   }
   unsigned first = snapshot->node_count;
   for (unsigned i = 0; i < snapshot->node_count; i++) {
      if (!strcmp(snapshot->nodes[i].id, start)) {
         first = i;
         break;
      }
   }
   if (first == snapshot->node_count) {
      return 0;
   }
   rr_ag_trace_visit_t queue[RR_AUDIO_GRAPH_MAX_NODES];
   gboolean visited[RR_AUDIO_GRAPH_MAX_NODES] = {0};
   unsigned head = 0, tail = 0;
   queue[tail++] = (rr_ag_trace_visit_t){first, 0};
   visited[first] = TRUE;
   size_t written = 0;
   while (head < tail) {
      rr_ag_trace_visit_t item = queue[head++];
      if (written < capacity) {
         out[written++] = item;
      }
      if (item.depth >= max_depth) {
         continue;
      }
      for (unsigned e = 0; e < snapshot->link_count; e++) {
         const rr_ag_view_link_t *link = &snapshot->links[e];
         if ((unsigned)link->kind > RR_AG_NUMBER || !(link_kind_mask & (1u << link->kind))) {
            continue;
         }
         unsigned from = upstream ? link->dst : link->src;
         unsigned to = upstream ? link->src : link->dst;
         if (from != item.node || to >= snapshot->node_count || visited[to]) {
            continue;
         }
         visited[to] = TRUE;
         queue[tail++] = (rr_ag_trace_visit_t){to, item.depth + 1};
      }
      for (unsigned e = 0; e < snapshot->typed_wire_count &&
                           e < RR_AUDIO_GRAPH_MAX_TYPED_WIRES; e++) {
         const rr_ag_view_typed_wire_t *wire = &snapshot->typed_wires[e];
         rr_ag_link_type_t kind = wire->signal_type == RR_SIGNAL_PCM ? RR_AG_NORMAL :
                                  wire->signal_type == RR_SIGNAL_BOOL ? RR_AG_CONTROL :
                                  wire->signal_type == RR_SIGNAL_NUMBER ? RR_AG_NUMBER : RR_AG_TYPED;
         if (!(link_kind_mask & (1u << kind))) continue;
         unsigned from = upstream ? wire->dst : wire->src;
         unsigned to = upstream ? wire->src : wire->dst;
         if (from != item.node || to >= snapshot->node_count || visited[to])
            continue;
         visited[to] = TRUE;
         queue[tail++] = (rr_ag_trace_visit_t){to, item.depth + 1};
      }
   }
   return written;
}
