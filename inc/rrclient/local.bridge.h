//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_LOCAL_BRIDGE_H
#define RRCLIENT_LOCAL_BRIDGE_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
bool rrclient_local_bridge_connect(const char *url);
/* Core-thread query: true when the selected local receiver has an approximate directory-grid location. */
bool rrclient_local_bridge_gps_active(void);
bool rrclient_local_bridge_connect_driver(const char *url, const char *driver);
/* Use a connected Kiwi, or choose an accessible random cached Kiwi receiver. */
bool rrclient_local_bridge_kiwi_tune_or_random(uint64_t hz, const char *mode);
size_t rrclient_local_bridge_streams(char ids[][64], char vfos[], size_t capacity);
/* HQ source identity is clock-domain based, not the active SDR driver:
 * 44.1 and 48 kHz both use the same stable .hq graph ID. Other source
 * rates remain on the narrowband resampling path until negotiated. */
static inline uint32_t rrclient_local_bridge_native_hq_rate(uint32_t rate) {
   return rate == 44100 || rate == 48000 ? rate : 0;
}
/* Returns the clock of the named registered PCM output. The .hq source
 * reports its actual 44.1/48 kHz input clock; the base ID reports 16 kHz. */
uint32_t rrclient_local_bridge_stream_sample_rate(const char *stream_id);
/* Core-thread capability probe for a live bridge source. IQ is an
 * independent complex RF signal, never its demodulated PCM output. */
bool rrclient_local_bridge_stream_has_iq(const char *stream_id);
/* Core-thread producer callback: valid native complex samples, before any
 * demodulator and independently of PCM routing or mixer state. Borrowed
 * frame remains valid only during the call. */
struct rrp_bridge_iq_frame;
typedef void (*rrclient_local_bridge_iq_frame_fn)(
   const char *stream_id, const struct rrp_bridge_iq_frame *frame, void *user);
void rrclient_local_bridge_set_iq_receiver(rrclient_local_bridge_iq_frame_fn fn,
                                           void *user);
/* Cumulative bytes on local Kiwi's remote sockets (audio and waterfall). Excludes bridge IPC and any server/relay transport already counted. */
void rrclient_local_bridge_traffic(uint64_t *rx, uint64_t *tx);
typedef struct {
   char id[64], driver[32];
   int pid;
   uint64_t ipc_in, ipc_out, pcm_bytes, pcm_frames, errors;
   uint64_t wire_rx, wire_tx, last_report_us;
} rr_local_bridge_stats_t;
/* Core-thread snapshot; GTK uses events or separately published values. */
size_t rrclient_local_bridge_stats_snapshot(rr_local_bridge_stats_t *out, size_t capacity);
#define RRCLIENT_KIWI_CONTROL_EVENT "client.kiwi.control.request"
#define RRCLIENT_KIWI_STATUS_EVENT "client.kiwi.control.status"
#define RRCLIENT_KIWI_STATUS_REQUEST "client.kiwi.control.status.request"
#define RRCLIENT_LOCAL_BRIDGE_ACTIVE_EVENT "client.local-bridge.active"
#define RRCLIENT_LOCAL_BRIDGE_ACTIVE_REQUEST "client.local-bridge.active.request"
#define RRCLIENT_LOCAL_BRIDGE_TUNE_REQUEST "client.local-bridge.tune.request"
typedef enum { RR_LOCAL_TUNE_FREQUENCY = 1, RR_LOCAL_TUNE_MODE, RR_LOCAL_TUNE_WIDTH } rr_local_tune_kind_t;
typedef struct {
   rr_local_tune_kind_t kind;
   char vfo; /* Zero selects the core-owned active local VFO. */
   uint64_t hz;
   char value[32];
} rr_local_tune_request_t;
/* Posts an owned copy; success means queued, not that the receiver accepted tuning. */
bool rrclient_local_bridge_request_tune(rr_local_tune_kind_t kind, char vfo, uint64_t hz, const char *value);
/* GTK reads copies of published core-owned bridge state; no borrowed pointers. */
typedef struct {
   char vfo;
   bool connected, waterfall;
   uint64_t frequency_hz;
   char mode[16];
   char rx_modes[256]; /* advertised by this bridge plugin, copied for GTK */
   char receiver_name[96], receiver_location[96];
   unsigned min_zoom, max_zoom;
} rr_local_bridge_ui_state_t;
bool rrclient_local_bridge_ui_state(rr_local_bridge_ui_state_t *out);
bool rrclient_local_bridge_ui_state_vfo(char vfo, rr_local_bridge_ui_state_t *out);
bool rrclient_local_bridge_ui_connected(const char *url);
/* True while rrbridge exists but has not reported the receiver online.
 * This is cancellable, not a successful Connected state. */
bool rrclient_local_bridge_ui_connecting(const char *url);
bool rrclient_local_bridge_ui_reconnecting(const char *url);
/* An SDR whose plugin exhausted retries is unreachable until the one-hour
 * cooldown expires. These queries are thread-safe for GTK's snapshot view. */
bool rrclient_local_bridge_ui_failed(const char *url);
int64_t rrclient_local_bridge_ui_unreachable_until(const char *url); /* monotonic microseconds */
bool rrclient_local_bridge_ui_expire_failures(void);
#define RRCLIENT_LOCAL_BRIDGE_WATERFALL_REQUEST "client.local-bridge.waterfall.request"
typedef struct {
   bool enabled;
   unsigned zoom;
   uint64_t center_hz;
   char vfo; /* 0 follows the active local receiver */
} rr_local_bridge_waterfall_request_t;
bool rrclient_local_bridge_request_waterfall(bool enabled, unsigned zoom, uint64_t center_hz);
bool rrclient_local_bridge_request_waterfall_vfo(char vfo, bool enabled, unsigned zoom, uint64_t center_hz);

#define RRCLIENT_LOCAL_BRIDGE_LIFECYCLE_REQUEST "client.local-bridge.lifecycle.request"
typedef struct {
   char url[1024];
   char driver[32];
   bool disconnect;
} rrclient_local_bridge_lifecycle_request_t;
typedef struct {
   char vfo;
   bool connected;
   char driver[32];
} rrclient_local_bridge_active_t;
typedef struct {
   char vfo;
   char control[32];
   char value[32];
} rrclient_kiwi_control_request_t;
typedef struct {
   char vfo;
   bool available;
   uint64_t frequency_hz;
   char mode[16];
} rrclient_kiwi_control_status_t;
void rrclient_local_bridge_controls_init(void);
bool rrclient_local_bridge_connected(const char *url);
bool rrclient_local_bridge_active(void);
/* Select an online local receiver and publish the room's new active VFO. */
bool rrclient_local_bridge_select_vfo(char vfo);
bool rrclient_local_bridge_waterfall(bool enabled, unsigned zoom);
bool rrclient_local_bridge_waterfall_at(bool enabled, unsigned zoom, uint64_t center_hz);
bool rrclient_local_bridge_waterfall_caps(unsigned *min_zoom, unsigned *max_zoom);
bool rrclient_local_bridge_state(uint64_t *hz, const char **mode);
bool rrclient_local_bridge_state_vfo(char vfo, uint64_t *hz, const char **mode);
bool rrclient_local_bridge_tune(uint64_t hz, const char *mode);
bool rrclient_local_bridge_tune_vfo(char vfo, uint64_t hz, const char *mode);
bool rrclient_local_bridge_set_frequency(char vfo, uint64_t hz);
/* Lightweight mode-capability probe for frontend selectors (no tune sent). */
bool rrclient_local_bridge_mode_supported(char vfo, const char *mode);
bool rrclient_local_bridge_set_mode(char vfo, const char *mode);
bool rrclient_local_bridge_set_width(char vfo, const char *width);
void rrclient_local_bridge_disconnect_url(const char *url);
void rrclient_local_bridge_disconnect(void);
/* Returns true if a local ! command was recognized and consumed. */
bool rrclient_local_bridge_command(const char *line);
bool rrclient_local_bridge_cli(int argc, char **argv);
#endif
