//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
/* Logical audio routing graph: control-plane model, no GTK or GStreamer. Runtime processing remains in fwdsp; graph mutation belongs to core.
 */
#ifndef RRCLIENT_AUDIO_GRAPH_H
#define RRCLIENT_AUDIO_GRAPH_H
#include <glib.h>
#include <stdbool.h>
typedef struct rr_audio_graph rr_audio_graph_t;
typedef enum { RR_AG_SOURCE, RR_AG_PROCESSOR, RR_AG_MIXER, RR_AG_SINK } rr_ag_node_type_t;
typedef enum { RR_AG_NORMAL = 0, RR_AG_BYPASS, RR_AG_CONTROL, RR_AG_NUMBER,
               RR_AG_TYPED } rr_ag_link_type_t;
#define RR_AG_CHANNEL_LEFT 1u
#define RR_AG_CHANNEL_RIGHT 2u
#define RR_AG_CHANNEL_STEREO (RR_AG_CHANNEL_LEFT | RR_AG_CHANNEL_RIGHT)
typedef enum { RR_AG_STOPPED, RR_AG_STARTING, RR_AG_HEALTHY, RR_AG_FAILED } rr_ag_health_t;
/* Input multiplicity is declared by the consumer, not inferred from its ID.
 * SINGLE: one source for the entire input; PER_CHANNEL: one source per
 * channel; MIX: the runtime consumer can sum independent sources. */
typedef enum { RR_AG_INPUT_SINGLE, RR_AG_INPUT_PER_CHANNEL, RR_AG_INPUT_MIX } rr_ag_input_policy_t;
rr_audio_graph_t *rr_audio_graph_new(void);
bool rr_audio_graph_set_input_policy(rr_audio_graph_t *graph, const char *id, rr_ag_input_policy_t policy);
/* Optional typed PCM clocks on the shared graph. Zero means unspecified or
 * absent for the corresponding source/sink side. A processor is the only
 * node allowed to change sample rate. Once declared, every connected PCM
 * edge must match clocks and a path can cross at most one rate converter.
 * Failed changes leave the previous graph intact. */
bool rr_audio_graph_set_pcm_rates(rr_audio_graph_t *graph, const char *id, guint32 input_rate_hz, guint32 output_rate_hz);
void rr_audio_graph_free(rr_audio_graph_t *graph);
bool rr_audio_graph_add_node(rr_audio_graph_t *graph, const char *id, rr_ag_node_type_t type);
/* Headless, plugin-neutral typed connection model. Only explicit registered
 * sockets can be joined; NO signal is inferred from labels or node IDs.
 * The calling host remains responsible for activating DSP/hardware sinks. */
bool rr_audio_graph_port_register(rr_audio_graph_t *graph, const char *node,
                                  guint32 socket_id, guint32 signal_type,
                                  gboolean output, guint32 rate_hz,
                                  gboolean allow_mix);
bool rr_audio_graph_port_register_named(rr_audio_graph_t *graph, const char *node,
                                        guint32 socket_id, guint32 signal_type,
                                        gboolean output, guint32 rate_hz,
                                        gboolean allow_mix, const char *label);
bool rr_audio_graph_port_set_label(rr_audio_graph_t *graph, const char *node,
                                   guint32 socket_id, const char *label);
bool rr_audio_graph_port_connect(rr_audio_graph_t *graph,
                                 const char *source, guint32 source_socket,
                                 const char *destination, guint32 destination_socket,
                                 guint64 *wire_id);
bool rr_audio_graph_port_disconnect(rr_audio_graph_t *graph, guint64 wire_id);
/* Headless, synchronous typed signal fanout. Borrowed payload is valid only
 * for the callback; no implicit sample-rate conversion, DSP allocation,
 * TX/PTT permission or hardware access is performed here. A host's receive
 * callback MUST independently authorize a hardware/PTT sink. */
typedef gboolean (*rr_audio_graph_typed_receive_fn)(
   const char *destination, guint32 socket_id, guint32 signal_type,
   const void *payload, gsize bytes, void *user);
/* Count actual connected consumers so high-rate IQ conversion can be skipped
 * when no component decoder is wired to the source. */
gsize rr_audio_graph_port_subscribers(const rr_audio_graph_t *graph,
                                     const char *source, guint32 source_socket,
                                     guint32 signal_type);
gsize rr_audio_graph_port_emit(const rr_audio_graph_t *graph,
                              const char *source, guint32 source_socket,
                              guint32 signal_type, const void *payload,
                              gsize bytes, rr_audio_graph_typed_receive_fn receive,
                              void *user);


bool rr_audio_graph_add_link(rr_audio_graph_t *graph, const char *src, const char *dst, rr_ag_link_type_t type);
bool rr_audio_graph_add_channel_link(rr_audio_graph_t *graph, const char *src, const char *dst, rr_ag_link_type_t type, unsigned channels);
/* Explicit source/destination pin masks; unlike legacy channel links the
 * output and input channel may differ (e.g. oscillator I -> LV2 R input). */
bool rr_audio_graph_add_port_link(rr_audio_graph_t *graph, const char *src, const char *dst, rr_ag_link_type_t type, unsigned source_channels,
                                  unsigned destination_channels);
/* Numeric control source -> typed input on an oscillator (0 Hz, 1 dB, 2 waveform). */
bool rr_audio_graph_add_numeric_link(rr_audio_graph_t *graph, const char *source, const char *oscillator, unsigned input);
bool rr_audio_graph_set_health(rr_audio_graph_t *graph, const char *id, rr_ag_health_t health);
bool rr_audio_graph_set_route(rr_audio_graph_t *graph, const char *id, char route);
/* Resolve a listener mix request into an existing, executable PCM bus.
 * 16 kHz sources requested on hq.mix traverse rx.mix -> rx16.resample ->
 * hq.mix (the configured HQ output clock). There is currently no reverse
 * HQ-to-rx.mix conversion; a NULL result means an unsupported route.
 * This only resolves listening buses, not TX transport or LV2 inputs. */
const char *rr_audio_graph_listen_bus(unsigned downstream_rate_hz, const char *requested_mixer);
/* Resolve one selected input; NULL means muted/no usable route. The BYPASS input is only selected when the normal source is FAILED, never mixed with it. */
const char *rr_audio_graph_input(const rr_audio_graph_t *graph, const char *dst);
/* Value-copy topology for frontends. Indices are local to each snapshot. */
/* Allow native sources, numeric controllers, modem/LV2 blocks and receiver
 * endpoints in the same graph; keep predictable bounded snapshot storage. */
#define RR_AUDIO_GRAPH_MAX_NODES 160
#define RR_AUDIO_GRAPH_MAX_LINKS 320
/* Typed ports are a distinct schema from the legacy L/R channel masks.
 * Socket IDs are module-local and stable across reorder/rename; signals are
 * RR_SIGNAL_* values from rustyscript/signal.gate.h. */
#define RR_AUDIO_GRAPH_MAX_TYPED_PORTS 512
#define RR_AUDIO_GRAPH_MAX_TYPED_PORTS_PER_NODE 32
#define RR_AUDIO_GRAPH_MAX_TYPED_WIRES 512
typedef struct {
   guint32 node, socket_id, signal_type, rate_hz;
   gboolean output;
   gboolean allow_mix;
   char label[48]; /* Presentation only; never used for connection identity. */
} rr_ag_view_port_t;
typedef struct {
   guint32 src, dst, source_socket, destination_socket, signal_type;
   guint64 wire_id;
} rr_ag_view_typed_wire_t;

#define RRCLIENT_AUDIO_GRAPH_RESULT "client.audio.graph.result"
typedef struct {
   char id[64];
   rr_ag_node_type_t type;
   rr_ag_input_policy_t input_policy;
   rr_ag_health_t health;
   char route;
   float input_gain_db[2]; /* Existing per-source L/R output trim */
   float port_gain_db[2];  /* Mixer L/R output or sink L/R input trim */
   char rig[96];           /* Display identity for an RX stream (site.rig), not its routing ID. */
   /* Source lineage metadata, captured on the client core thread for the
    * exact stream ID. The joined-room mapping confirms a receiver URL, not
    * the physical station or accuracy of its self-declared grid. Empty
    * fields explicitly mean unknown, not the client's default station. */
   char stream_profile[128], stream_room[128];
   char receiver_url[512], receiver_grid[16];
   gboolean receiver_room_confirmed;
   guint32 rate_hz;            /* Actual core PCM rate, or requested device rate. */
   guint32 downstream_rate_hz; /* 0 if no separately specified downstream clock. */
   guint8 channels;            /* 1 mono, 2 stereo, 0 not known. */
   guint8 sample_format;       /* rr_pcm_sample_format_t when known, 0 otherwise. */
   gboolean rate_requested;    /* rate_hz is configured/requested, not measured. */
   gboolean resampling;        /* A real converter is in this node's signal path. */
   gboolean pcm_output;        /* Core PCM hub output supports independent consumers. */
   gboolean read_only;         /* Never offer routing/gain edits for this node. */
   gboolean signal_valid;      /* Core-published scalar detector status. */
   float signal_level;         /* 0..1; no GTK access to live core state. */
   guint32 queued_ms;          /* Buffered PCM in the mix clock domain. */
   guint64 dropped_frames;     /* Overruns since source registration. */
   guint64 starvation_events;  /* Recovery/rebuffer events since registration. */
} rr_ag_view_node_t;
/* A PCM output is independent of the node's gain/route-edit permissions.
 * Producers set this when their output is delivered through the PCM hub. */
static inline bool rr_audio_graph_pcm_output(const rr_ag_view_node_t *node) {
   return node && node->pcm_output;
}
typedef struct {
   guint32 src, dst;
   rr_ag_link_type_t kind;
   guint8 channels;     /* source L=1, R=2; legacy accessor */
   guint8 src_channels; /* output pin channel mask */
   guint8 dst_channels; /* input pin channel mask */
   guint8 control_pin;  /* RR_AG_NUMBER: 0 frequency, 1 level, 2 waveform */
} rr_ag_view_link_t;
typedef struct {
   guint32 node_count, link_count;
   rr_ag_view_node_t nodes[RR_AUDIO_GRAPH_MAX_NODES];
   rr_ag_view_link_t links[RR_AUDIO_GRAPH_MAX_LINKS];
   guint32 typed_port_count, typed_wire_count;
   rr_ag_view_port_t typed_ports[RR_AUDIO_GRAPH_MAX_TYPED_PORTS];
   rr_ag_view_typed_wire_t typed_wires[RR_AUDIO_GRAPH_MAX_TYPED_WIRES];
} rr_audio_graph_snapshot_t;
/* Read-only bounded graph traversal. The public routing.trace() scripting
 * API and decoded-image provenance consume the same topology semantics.
 * No GTK state, audio DSP objects, or routing mutations are involved. */
typedef struct {
   guint32 node, depth;
} rr_ag_trace_visit_t;
size_t rr_audio_graph_snapshot_walk(const rr_audio_graph_snapshot_t *snapshot, const char *start, bool upstream, unsigned max_depth, unsigned link_kind_mask,
                                    rr_ag_trace_visit_t *out, size_t capacity);
/* Candidate origin collection is bounded and pure (no network, GUI, or
 * graph mutation). Explicitly separates ambiguity from unknown boundaries. */
typedef enum { RR_AG_ORIGIN_UNKNOWN = 0, RR_AG_ORIGIN_SINGLE_CANDIDATE, RR_AG_ORIGIN_AMBIGUOUS } rr_ag_origin_status_t;
typedef struct {
   rr_ag_origin_status_t status;
   guint32 candidate_count, visited_nodes;
   gboolean unresolved_boundary;
   guint32 nodes[RR_AUDIO_GRAPH_MAX_NODES];
} rr_ag_origins_t;
/* Returns false for missing IDs, invalid snapshots, or channel masks.
 * Node indices refer only to the supplied snapshot, never remote nodes. */
bool rr_audio_graph_snapshot_origins(const rr_audio_graph_snapshot_t *snapshot, const char *start, unsigned destination_channels, rr_ag_origins_t *result);
/* Use (1u<<RR_AG_NORMAL)|(1u<<RR_AG_BYPASS) for PCM provenance. */
bool rr_audio_graph_snapshot(const rr_audio_graph_t *graph, rr_audio_graph_snapshot_t *out);
/* Copy a validated PCM subgraph into one host-owned graph under a stable
 * namespace (e.g. a rig UUID). Transactional: failure leaves destination
 * unchanged. This enables one server graph to contain independent rig
 * chains, rather than one graph allocation per rig. Pages are UI-only. */
bool rr_audio_graph_append_pcm_snapshot(rr_audio_graph_t *graph, const rr_audio_graph_snapshot_t *source, const char *namespace_id);
guint rr_audio_graph_node_count(const rr_audio_graph_t *graph);
guint rr_audio_graph_link_count(const rr_audio_graph_t *graph);
#endif
