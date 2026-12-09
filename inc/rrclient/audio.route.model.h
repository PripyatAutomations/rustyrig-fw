// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_AUDIO_ROUTE_MODEL_H
#define RRCLIENT_AUDIO_ROUTE_MODEL_H
#include <stdbool.h>
#include <stddef.h>
#include <rrclient/audio.graph.h>

/* Pure routing snapshot representation. Consumer retains ownership of state. */
typedef struct {
   bool remote_rx, serial_rx;
   unsigned remote_gain_percent, serial_gain_percent;
   /* Physical device capture and authorized decoded-talker playback.
    * A TX audio connection never grants PTT or a transmitter privilege. */
   bool capture_to_rx, tx_playback;
   /* HQ TX mixer -> rig-owned playback endpoint. Independent of remote
    * talker -> TX bus and of graph-owned shared physical sinks. */
   bool playback_to_device;
   /* Final 16 kHz modem input cable after the shared modem gain/bus.
    * This is distinct from the RX and decoded talker inputs to that bus. */
   bool modem_input_enabled;
   /* Authorized talker PTT -> backend control cable. A disconnected cable
    * can inhibit key-down; it can never originate a key-down request. */
   bool ptt_control_enabled;
   /* The two 16-kHz producers (rig capture and decoded transport) may
    * independently fan out to network, serial and hardware playback.
    * Capture monitor feeds the physical playback bus without keying PTT. */
   bool talkback_to_codec, talkback_to_serial, capture_monitor;
   /* Generic auxiliary PCM producer -> transport input. Modems are one
    * possible provider; this never grants a rig TX or PTT connection. */
   bool aux_to_transport;
   /* Independent 16 kHz auxiliary PCM -> HQ playback bus, never PTT. */
   bool aux_to_playback;
} rr_audio_route_state_t;
typedef enum {
   RR_AUDIO_ROUTE_SOURCE_CAPTURE = 0,
   RR_AUDIO_ROUTE_SOURCE_TRANSPORT = 1,
   RR_AUDIO_ROUTE_SOURCE_AUX_PCM = 2,
   RR_AUDIO_ROUTE_SOURCE_COUNT = 3
} rr_audio_route_source_t;
typedef enum {
   RR_AUDIO_ROUTE_SINK_TRANSPORT = 0,
   RR_AUDIO_ROUTE_SINK_AUX_PCM = 1, /* generic auxiliary PCM consumer */
   RR_AUDIO_ROUTE_SINK_PLAYBACK = 2,
   RR_AUDIO_ROUTE_SINK_COUNT = 3
} rr_audio_route_sink_t;
/* Legacy snapshot fields still address the auxiliary PCM branch.
 * These are aliases only; the core routing graph has no special modem
 * semantics, and serial bytes always use separate typed connections. */
#define RR_AUDIO_ROUTE_SINK_SERIAL RR_AUDIO_ROUTE_SINK_AUX_PCM
#define RR_AUDIO_ROUTE_SINK_MODEM_AUDIO RR_AUDIO_ROUTE_SINK_AUX_PCM
typedef struct {
   bool enabled[RR_AUDIO_ROUTE_SOURCE_COUNT][RR_AUDIO_ROUTE_SINK_COUNT];
   unsigned gain[RR_AUDIO_ROUTE_SINK_COUNT];
} rr_audio_route_matrix_t;
bool rr_audio_route_compile_matrix(const rr_audio_route_state_t *state, rr_audio_route_matrix_t *out);
bool rr_audio_route_matrix_connected(const rr_audio_route_matrix_t *plan, rr_audio_route_source_t from, rr_audio_route_sink_t to);
/* Version-6 development routing: one executable policy per rig plus
 * independent physical sound-card nodes and per-channel PCM cables. */
#define RR_AUDIO_ROUTE_MAX_RIGS 128u
#define RR_AUDIO_ROUTE_RIG_BLOCKS 14u
typedef struct {
   char uuid[64];
   /* Empty inherits the rig's configured device; "default" selects
    * the server Pulse/PipeWire default, otherwise use a discovered name. */
   char capture_device[256], playback_device[256];
   /* Imported explicit fwdsp pipeline references, owned by the graph after
    * first-boot conversion. These do not claim a hardware sound card. */
   char source_endpoint[256], sink_endpoint[256];
   /* 0 = inherit existing capture; 1 = stereo left; 2 = stereo right.
    * The two explicit choices share one physical fwdsp capture worker. */
   unsigned capture_channel;
   /* Optional native speaker lane assignment; 0=inherited rig config.
    * Layout and physical pins are zero-based and persist in snapshot v6. */
   unsigned playback_channels, playback_left_channel, playback_right_channel;
   rr_audio_route_state_t state;
   double x[RR_AUDIO_ROUTE_RIG_BLOCKS], y[RR_AUDIO_ROUTE_RIG_BLOCKS];
   bool placed[RR_AUDIO_ROUTE_RIG_BLOCKS];
   /* Explicit read-only VFO observations feeding this backend's inputs.
    * No implicit TX/PTT wiring or control permissions are inferred. */
   char frequency_source_rig[64], mode_source_rig[64];
} rr_audio_route_rig_t;
/* Common client/server device selection model. Lists are semicolon-delimited,
 * owned by the caller and may have any number of unique endpoints. The
 * primary entries retain their compatibility device/worker identities. */
typedef struct {
   char *name;
   bool capture, primary;
} rr_audio_route_device_selection_t;
/* Returns GPtrArray of rr_audio_route_device_selection_t*, with owned
 * elements; use g_ptr_array_unref(). No fixed sound-card count. */
GPtrArray *rr_audio_route_devices_collect(const char *captures, const char *playbacks, const char *primary_capture, const char *primary_playback);
/* Stable profile setting key derived from the Pulse card name, not its
 * ephemeral card index. Caller frees the returned string. */
char *rr_audio_route_card_profile_key(const char *card_name);
#define RR_AUDIO_ROUTE_MAX_MODEMS 64u
typedef struct {
   char rig_uuid[64], name[96];
   bool network, playback;
   bool hq_input; /* Explicit native-rate RX cable for APRS9600; no TX. */
   /* Position-only entries continue inheriting the rig's live PCM policy. */
   bool inherit_routing;
   double x, y;
   bool placed;
} rr_audio_route_modem_t;
/* Independent physical output nodes in the server/client routing document.
 * A node is a selected Pulse/PipeWire sink, not a transport or rig.
 * Source edges refer to one rig's HQ mixer L/R lane. No implicit PTT. */
#define RR_AUDIO_ROUTE_MAX_SINKS 32u
#define RR_AUDIO_ROUTE_MAX_SINK_EDGES 256u
typedef struct {
   char name[256];
   unsigned sample_rate_hz; /* 44100 / 48000 */
   unsigned channels;       /* 2,4,6,8 physical lanes */
   double x, y;
} rr_audio_route_sink_node_t;
typedef struct {
   char rig_uuid[64];
   unsigned source_channel; /* Existing HQ mixer L/R = 0/1 */
   unsigned sink_index;     /* Stable index into document sinks */
   unsigned sink_channel;   /* Physical channel index */
   unsigned gain_percent;   /* 0..200 */
} rr_audio_route_sink_edge_t;
/* Standalone physical capture sources. Keep existing sink and rig fields
 * unmodified so v5 snapshots remain valid when no capture nodes are present.
 * An explicit cable feeds one HQ RX mixer channel; no TX/PTT implication. */
#define RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES 16u
#define RR_AUDIO_ROUTE_MAX_CAPTURES 64u
#define RR_AUDIO_ROUTE_MAX_CAPTURE_EDGES 256u
typedef struct {
   char name[256];          /* Input PCM device; empty for output-only card */
   unsigned sample_rate_hz; /* 44100/48000 input, 0 when input disabled */
   unsigned channels;       /* 0/1/2 input channels */
   unsigned sink_ref;       /* 1-based optional backing output sink index */
   unsigned virtual_slot;   /* 0=existing physical card, N+1=owned virtual DSP N */
   double x, y;
} rr_audio_route_capture_node_t;
/* The capture array is the unified physical card block inventory. Each
 * source has optional capture pins and/or sink_ref's playback pins;
 * existing sink arrays remain execution data for backwards compatibility. */
typedef struct {
   unsigned capture_index;  /* Stable document index */
   unsigned source_channel; /* Hardware channel 0/1 */
   char rig_uuid[64];       /* Destination rig HQ RX mixer */
   unsigned target_channel; /* HQ mixer L/R */
   unsigned gain_percent;   /* 0..200 */
} rr_audio_route_capture_edge_t;
#define RR_AUDIO_ROUTE_MAX_SDR_SLICES 64u
#define RR_AUDIO_ROUTE_SDR_BLOCKS 4u
typedef struct {
   char name[64]; /* e.g. sdr0.slice0; no rig UUID */
   bool edges[3]; /* source→mix, mix→codec, codec→transport */
   double x[RR_AUDIO_ROUTE_SDR_BLOCKS], y[RR_AUDIO_ROUTE_SDR_BLOCKS];
   bool placed[RR_AUDIO_ROUTE_SDR_BLOCKS];
   /* Explicit RX-only VFO_OUT -> FREQ_IN connection; never grants PTT. */
   char frequency_source_rig[64];
   char mode_source_rig[64];
} rr_audio_route_sdr_t;
/* Server-owned visual page metadata. Execution remains one continuous
 * graph; page membership never grants a physical routing privilege. */
#define RR_AUDIO_ROUTE_MAX_PAGES 64u
#define RR_AUDIO_ROUTE_MAX_PAGE_BLOCKS 512u
typedef struct {
   unsigned id;
   char title[80], description[256];
} rr_audio_route_page_t;
typedef struct {
   char block_id[128];
   unsigned page_id;
} rr_audio_route_page_block_t;
/* A trunk pair is visual graph topology; successful second-end wiring
 * resolves to an existing validated route policy. No extra DSP channel. */
#define RR_AUDIO_ROUTE_MAX_TRUNKS 32u
#define RR_AUDIO_ROUTE_TRUNK_MAX_CIRCUITS 31u
typedef struct {
   unsigned type, role;
   unsigned direction; /* 0 spare, 1 A>B, 2 B>A */
   char source[128], destination[128];
   unsigned source_pin, destination_pin;
} rr_audio_route_trunk_circuit_t;
typedef struct {
   char id[64];
   char label[96]; /* Shared visible/scriptable tape label on both ends. */
   unsigned page[2]; /* A and B may move independently */
   double x[2], y[2];
   unsigned circuits;
   rr_audio_route_trunk_circuit_t channel[RR_AUDIO_ROUTE_TRUNK_MAX_CIRCUITS];
} rr_audio_route_trunk_t;
typedef struct {
   rr_audio_route_state_t defaults;
   unsigned trunk_count;
   rr_audio_route_trunk_t trunks[RR_AUDIO_ROUTE_MAX_TRUNKS];
   unsigned page_count, next_page_id, page_block_count;
   rr_audio_route_page_t pages[RR_AUDIO_ROUTE_MAX_PAGES];
   rr_audio_route_page_block_t page_blocks[RR_AUDIO_ROUTE_MAX_PAGE_BLOCKS];
   unsigned sdr_count;
   rr_audio_route_sdr_t sdrs[RR_AUDIO_ROUTE_MAX_SDR_SLICES];
   unsigned rig_count;
   rr_audio_route_rig_t rigs[RR_AUDIO_ROUTE_MAX_RIGS];
   /* Optional per-worker source routing overrides. When absent, the
    * ordinary per-rig aux route policy remains authoritative. */
   unsigned modem_count;
   rr_audio_route_modem_t modems[RR_AUDIO_ROUTE_MAX_MODEMS];
   unsigned sink_count, sink_edge_count;
   rr_audio_route_sink_node_t sinks[RR_AUDIO_ROUTE_MAX_SINKS];
   rr_audio_route_sink_edge_t sink_edges[RR_AUDIO_ROUTE_MAX_SINK_EDGES];
   unsigned capture_count, capture_edge_count;
   rr_audio_route_capture_node_t captures[RR_AUDIO_ROUTE_MAX_CAPTURES];
   rr_audio_route_capture_edge_t capture_edges[RR_AUDIO_ROUTE_MAX_CAPTURE_EDGES];
} rr_audio_route_document_t;
/* Name is the serial/PCM worker name, not its display label or an fd.
 * This never conveys permission for PTT or physical rig transmission. */
rr_audio_route_sdr_t *rr_audio_route_document_sdr(rr_audio_route_document_t *doc, const char *name, bool create);
bool rr_audio_route_document_sdr_edge(const rr_audio_route_document_t *doc, const char *name, unsigned edge);
rr_audio_route_modem_t *rr_audio_route_document_modem(rr_audio_route_document_t *doc, const char *rig_uuid, const char *name, bool create);
void rr_audio_route_document_modem_state(const rr_audio_route_document_t *doc, const char *rig_uuid, const char *name, bool *network, bool *playback);
bool rr_audio_route_document_modem_hq_input(const rr_audio_route_document_t *doc, const char *rig_uuid, const char *name);
void rr_audio_route_document_init(rr_audio_route_document_t *doc);
/* Server page IDs survive save/reload. Legacy nodes are on Page 1. */
bool rr_audio_route_page_add(rr_audio_route_document_t *doc, const char *title, const char *description, unsigned *id);
/* Delete a non-default page only when empty, unless explicitly allowed
 * to delete supported independent soundcard blocks and self-contained
 * trunks. Rig-owned blocks, remote workers and cross-page trunks are
 * protected; the operation validates a cloned document atomically. */
bool rr_audio_route_page_remove(rr_audio_route_document_t *doc, unsigned id, bool delete_blocks);
bool rr_audio_route_page_update(rr_audio_route_document_t *doc, unsigned id, const char *title, const char *description);
unsigned rr_audio_route_page_of(const rr_audio_route_document_t *doc, const char *block_id);
bool rr_audio_route_page_move(rr_audio_route_document_t *doc, const char *block_id, unsigned page_id);
bool rr_audio_route_page_valid(const rr_audio_route_document_t *doc, unsigned page_id);
/* Trunks are created A+B on the same page. Moving either end does not
 * move the peer. Pin P(n+1) is always an unbound spare, capped at 31 active. */
bool rr_audio_route_trunk_add(rr_audio_route_document_t *doc, unsigned page, double x, double y, unsigned *index);
bool rr_audio_route_trunk_move(rr_audio_route_document_t *doc, unsigned index, unsigned end, unsigned page);
bool rr_audio_route_trunk_remove(rr_audio_route_document_t *doc, unsigned index);
/* Pair-wide description; edits are graph metadata and never change PCM flow. */
bool rr_audio_route_trunk_set_label(rr_audio_route_document_t *doc, unsigned index, const char *label);
rr_audio_route_rig_t *rr_audio_route_document_ensure(rr_audio_route_document_t *doc, const char *rig_uuid);
/* Remove the rig and every dependent route, keeping shared physical cards. */
bool rr_audio_route_document_remove_rig(rr_audio_route_document_t *doc, const char *uuid, const char *alias);
/* Provision the complete initial RX, TX and authorized-PTT chain for a
 * NEW rig in the one server-wide document. The rig gets its own page for
 * organization; pages never partition the executable graph. This is
 * transactional and idempotent (existing rigs are not moved or rewired).
 * Runtime device selection stays explicit and cannot key a transmitter. */
bool rr_audio_route_document_provision_rig(rr_audio_route_document_t *doc, const char *rig_uuid, const char *alias, unsigned *page_id);
/* Add a self-owned exported virtual PCM pair; no default TX/PTT links.
 * The host prefix is rrserver or rrclient, never a remote peer's device
 * catalog. Returns the stable 0-based slot and capture block index. */
bool rr_audio_route_document_add_virtual_sound(rr_audio_route_document_t *doc, const char *host,
                                               unsigned *slot, unsigned *capture_index);
rr_audio_route_state_t rr_audio_route_document_state(const rr_audio_route_document_t *doc, const char *rig_uuid);
bool rr_audio_route_document_parse(const char *text, rr_audio_route_document_t *out, char *error, size_t error_size);
char *rr_audio_route_document_format(const rr_audio_route_document_t *doc);
typedef enum { RR_AUDIO_ROUTE_PORT_PCM, RR_AUDIO_ROUTE_PORT_NUMBER, RR_AUDIO_ROUTE_PORT_BOOLEAN } rr_audio_route_signal_t;
/* A zero multiplicity on an output means unlimited tee/fan-out.
 * Inputs currently use a positive value for maximum attached producers. */
#define RR_AUDIO_ROUTE_FANOUT_UNLIMITED 0u
typedef struct {
   const char *block_id, *kind, *pin_id, *unit;
   rr_audio_route_signal_t signal;
   bool output;
   unsigned multiplicity, rate_hz;
   bool has_range;
   double minimum, maximum, current;
   bool current_valid;
} rr_audio_route_port_descriptor_t;
const char *rr_audio_route_default(void);
unsigned rr_audio_route_port_count(void);
bool rr_audio_route_port_at(unsigned index, const rr_audio_route_state_t *state, rr_audio_route_port_descriptor_t *out);
/* A rig exists on the server, never inside a normal local client graph.
 * These are descriptive capabilities; only explicitly wired PCM routes run.
 * The host supplies stable rig UUID/alias and configured endpoint presence. */
/* The rig patchbay block itself is control-only. PCM lives on codec,
 * mixer and generic device blocks. Keep the legacy capability inventory
 * below for wire-protocol compatibility with existing administrators. */
unsigned rr_audio_route_rig_control_port_count(void);
unsigned rr_audio_route_rig_port_count(bool has_rx, bool has_tx);
bool rr_audio_route_rig_port_at(const char *rig_id, unsigned index, bool has_rx, bool has_tx, rr_audio_route_port_descriptor_t *out);
/* The endpoint host supplies the actual 44.1/48 kHz sound-card rate. */
bool rr_audio_route_rig_port_at_rate(const char *rig_id, unsigned index, bool has_rx, bool has_tx, unsigned hq_rate, rr_audio_route_port_descriptor_t *out);
/* A server rig owns two logical codec fan-out blocks. They represent the
 * existing fwdsp channel workers, not additional codec instances or devices.
 * encode=true: PCM input -> negotiated remote encoders.
 * encode=false: authorized decoded talker PCM -> graph output.
 * block_id is caller-owned stable storage, e.g. "<rig UUID>.tx.codec". */
/* Stable codec block identity shared by the editor and server PCM adapters.
 * The rig UUID is the identity; its alias is presentation only. */
/* The same logical fwdsp transport endpoint the client calls
 * tx.transport: one named block with PCM input to negotiated encoder
 * fan-out and PCM output from the authorized decoder fan-in. The
 * server still owns channel subscriptions and PTT authorization.
 * The historical .tx.codec/.rx.codec names remain accepted for compatibility. */
/* A modem, LV2 processor, soundboard, transport or device exposes audio
 * through the same PCM pin contract. This deliberately knows nothing
 * about the block's purpose or any separate byte/PTT/control pins. */
bool rr_audio_route_pcm_endpoint_port(const char *block_id, unsigned sample_rate_hz, bool output, rr_audio_route_port_descriptor_t *out);
bool rr_audio_route_transport_id(const char *rig_uuid, char *out, size_t capacity);
bool rr_audio_route_transport_port_at(const char *block_id, bool output, rr_audio_route_port_descriptor_t *out);
bool rr_audio_route_codec_id(const char *rig_uuid, bool encode, char *out, size_t capacity);
bool rr_audio_route_codec_port_at(const char *block_id, bool encode, rr_audio_route_port_descriptor_t *out);
/* Generic capture/playback devices, independent of any rig backend.
 * The rig UUID identifies the configured instance until full graph-owned
 * device UUIDs replace this backwards-compatible inventory association. */
bool rr_audio_route_device_id(const char *rig_uuid, bool capture, char *out, size_t capacity);
bool rr_audio_route_device_port_at(const char *block_id, bool capture, unsigned rate_hz, rr_audio_route_port_descriptor_t *out);

const void *rr_audio_route_pcm_gain(const void *pcm, size_t bytes, unsigned gain_percent);
/* The same bounded topology feeds rrserver's remote catalog and any GTK/TUI
 * editor. IDs, nodes, ports and connectivity are not a UI implementation. */
typedef struct {
   const char *id, *label, *kind;
   bool source, sink;
   unsigned gain_percent;
} rr_audio_route_node_t;
typedef struct {
   unsigned src, dst;
} rr_audio_route_edge_t;
#define RR_AUDIO_ROUTE_MAX_NODES 5
#define RR_AUDIO_ROUTE_MAX_EDGES 4
typedef struct {
   unsigned node_count, edge_count;
   rr_audio_route_node_t nodes[RR_AUDIO_ROUTE_MAX_NODES];
   rr_audio_route_edge_t edges[RR_AUDIO_ROUTE_MAX_EDGES];
} rr_audio_route_topology_t;
/* Compiled executable RX paths for the currently supported graph. The
 * server runs these sinks, rather than independently reimplementing the
 * topology switches. TX/PTT are deliberately outside this execution plan. */
typedef struct {
   bool remote_rx, serial_rx;
   unsigned remote_gain_percent, serial_gain_percent;
} rr_audio_route_execution_t;
/* The canonical executable 16-kHz PCM fabric: two producers may tee
 * to any of three admitted sinks. All links are validated by the same
 * rr_audio_graph used by the local patchbay. Existing v2 topology accessors
 * remain for older clients but are not the server's routing executor. */
rr_audio_graph_t *rr_audio_route_fabric_create(const rr_audio_route_state_t *state);
rr_audio_graph_t *rr_audio_route_fabric_create_rate(const rr_audio_route_state_t *state, unsigned hq_rate);
/* Compose every rig explicitly provisioned in a server-wide document into
 * ONE shared PCM topology. UUID namespacing avoids cross-rig collisions.
 * NULL means a rate, topology or bounded graph capacity error; there is no
 * implicit cross-rig connection. Runtime registry rigs without an override
 * must be supplied by the host separately. */
rr_audio_graph_t *rr_audio_route_document_pcm_graph(const rr_audio_route_document_t *doc, unsigned hq_rate);
bool rr_audio_route_compile_execution(const rr_audio_route_state_t *state, rr_audio_route_execution_t *out);
bool rr_audio_route_topology(const rr_audio_route_state_t *state, rr_audio_route_topology_t *out);
/* Build the *same* core rr_audio_graph used locally. Server owns the
 * execution lifetime, client owns only a read-only projection. */
rr_audio_graph_t *rr_audio_route_graph_create(const rr_audio_route_state_t *state);
#endif
