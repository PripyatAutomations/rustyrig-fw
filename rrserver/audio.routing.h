// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSERVER_AUDIO_ROUTING_H
#define RRSERVER_AUDIO_ROUTING_H
#include <rrclient/audio.route.model.h>
/* Compatibility aliases for the existing server-facing event/PCM handlers.
 * Descriptor data and validation belong to the shared client/server model. */
typedef rr_audio_route_state_t rrserver_audio_route_t;
typedef rr_audio_route_signal_t rrserver_audio_signal_t;
typedef rr_audio_route_port_descriptor_t rrserver_audio_port_descriptor_t;
#define RR_SRV_PORT_PCM RR_AUDIO_ROUTE_PORT_PCM
#define RR_SRV_PORT_NUMBER RR_AUDIO_ROUTE_PORT_NUMBER
#define RR_SRV_PORT_BOOLEAN RR_AUDIO_ROUTE_PORT_BOOLEAN
unsigned rrserver_audio_routing_port_count(void);
bool rrserver_audio_routing_port_at(unsigned index, rrserver_audio_port_descriptor_t *out);
const char *rrserver_audio_routing_default(void);
bool rrserver_audio_routing_parse(const char *text, rrserver_audio_route_t *out, char *error, size_t error_size);
bool rrserver_audio_routing_apply(const char *text);
rrserver_audio_route_t rrserver_audio_routing_current(void);
rrserver_audio_route_t rrserver_audio_routing_current_rig(const char *rig_uuid);
/* A per-modem native HQ input cable. False immediately gates APRS9600 RX
 * without changing rig PCM routing or another modem's input. */
bool rrserver_audio_routing_modem_hq_input(const char *rig_uuid, const char *worker_name);
/* PTT authorization is external; this graph wire only inhibits key-down. */
bool rrserver_audio_routing_ptt_allowed(const char *rig_uuid);
/* Reject editing an active rig's PTT control path during transmission. */
bool rrserver_audio_routing_ptt_changed(const char *snapshot);
/* Copy the validated wiring plan into a stack value before a PCM callback
 * dispatches; fwdsp and the transport subscription loop stay unchanged. */
bool rrserver_audio_routing_plan_rig(const char *rig_uuid, rr_audio_route_matrix_t *out);
/* Per-worker overrides inherit the rig plan unless explicitly stored. */
bool rrserver_audio_routing_plan_modem(const char *rig_uuid, const char *modem_name, rr_audio_route_matrix_t *out);
/* Caller owns returned text. This is the actual, revisioned executable
 * per-rig graph, not an RX-only configuration checkbox snapshot. */
char *rrserver_audio_routing_snapshot(void);
/* Copy the complete authoritative physical graph under its revision lock.
 * Caller supplies heap storage; no GTK or fwdsp dependency. */
bool rrserver_audio_routing_sink_snapshot(rr_audio_route_document_t *out);
/* Lightweight check for graph-owned physical cards, safe on PCM paths. */
bool rrserver_audio_routing_has_physical_cards(void);
/* Read-only, bounded PCM topology for one physical rig's current server
 * routing policy (including inherited defaults). The caller validates the
 * rig UUID against the registry; this function never grants rig/room access.
 * Both result and origin query use caller-owned value snapshots. */
bool rrserver_audio_routing_graph_snapshot_rig(const char *rig_uuid, rr_audio_graph_snapshot_t *out);
/* One namespaced PCM topology for all currently registered server rigs,
 * composed from the same shared graph model as the client. It includes
 * default-inherited rigs with no saved per-rig routing override.
 * This is a read-only topology snapshot, not a new DSP executor. */
bool rrserver_audio_routing_graph_snapshot_all(rr_audio_graph_snapshot_t *out);
bool rrserver_audio_routing_graph_origins_rig(const char *rig_uuid, const char *endpoint, unsigned channel_mask, rr_ag_origins_t *out);
/* Explicit, administrator-saved auxiliary source connections only. A script
 * does not inherit generic modem/rig defaults or obtain PTT privileges. */
typedef void (*rrserver_script_pcm_route_visit_fn)(const char *rig_uuid, void *user);
void rrserver_audio_routing_script_routes(const char *source, rrserver_script_pcm_route_visit_fn visit, void *user);
void rrserver_audio_routing_script_status(const char *rig_uuid, const char *source, bool *network, bool *playback);
/* Missing slice rows default to a complete RX chain. */
bool rrserver_audio_routing_sdr_edge(const char *slice, unsigned edge);
/* Returns the explicitly wired rig UUID, or false if unconnected. */
bool rrserver_audio_routing_sdr_frequency_source(const char *slice, char *uuid, size_t capacity);
bool rrserver_audio_routing_sdr_mode_source(const char *slice, char *uuid, size_t capacity);
typedef struct rrserver_vfo_control_link {
   char source_rig[64], destination_rig[64];
   bool mode; /* false: VFO_OUT→FREQ, true: MODE_OUT→MODE */
} rrserver_vfo_control_link_t;
/* The caller gets a copied graph snapshot; never a mutable route_doc ptr. */
size_t rrserver_audio_routing_control_links(rrserver_vfo_control_link_t *out, size_t capacity);

/* Return a configured physical device override, if present. No pointer
 * into mutable graph state escapes the routing lock. */
bool rrserver_audio_routing_device_for_rig(const char *rig_uuid, bool capture, char *out, size_t capacity);
/* Explicit imported fwdsp endpoints supersede old rig audio.source/sink config. */
bool rrserver_audio_routing_endpoint_for_rig(const char *rig_uuid, bool sink, char *out, size_t capacity);
/* Atomic first-boot import; never overwrites an existing admin graph. */
bool rrserver_audio_routing_import_save(const char *snapshot);
/* Compare staged names with the live graph before any worker restart. */
/* Optional graph-selected capture lane: -1 inherits, 0 left, 1 right. */
int rrserver_audio_routing_capture_channel(const char *rig_uuid);
bool rrserver_audio_routing_devices_changed(const char *snapshot);
/* Saved physical output layout, if explicitly present in this rig's
 * revisioned graph. Out values are always initialized on lookup. */
bool rrserver_audio_routing_playback_layout(const char *rig_uuid, unsigned *channels, unsigned *left, unsigned *right);
/* HQ mix requirements for a newly staged routing document. */
bool rrserver_audio_routing_needs_engine(const char *snapshot);
/* Persist server-owned physical cards independently of rigs. Card selection
 * alone never creates a network stream or opens a microphone. The admin
 * command controls access; only an authenticated owner may update cards. */
bool rrserver_audio_card_set(const char *card, bool selected, const char *profile);
bool rrserver_audio_card_get(const char *card, bool *selected, char *profile, size_t capacity);
/* Passed to the shared headless profile-restoration helper at startup. */
const char *rrserver_audio_card_profile_setting(const char *setting_key);
/* Read-only snapshot of configured physical cards for the signed global
 * service catalog. No PCM streams or access tokens are included. */
typedef void (*rrserver_audio_card_visit_fn)(const char *name, bool selected, const char *profile, void *userdata);
void rrserver_audio_card_foreach(rrserver_audio_card_visit_fn visit, void *userdata);
bool rrserver_audio_routing_document_validate(const char *text, char *error, size_t error_size);
const void *rrserver_audio_routing_process(const void *pcm, size_t bytes, unsigned gain_percent);
/* Missing row => configured initial routing; saved row always overrides it.
 * INVALID and DB_ERROR are reported, not silently treated as defaults. */
typedef enum { RR_SRV_AUDIO_ROUTE_DEFAULT, RR_SRV_AUDIO_ROUTE_SAVED, RR_SRV_AUDIO_ROUTE_INVALID, RR_SRV_AUDIO_ROUTE_DB_ERROR } rrserver_audio_load_result_t;
rrserver_audio_load_result_t rrserver_audio_routing_load(bool automatic);
#endif
