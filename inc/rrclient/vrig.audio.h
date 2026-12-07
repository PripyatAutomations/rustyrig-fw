// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_VRIG_AUDIO_H
#define RRCLIENT_VRIG_AUDIO_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define RR_VRIG_AUDIO_REQUEST "client.routing.vrig.audio.request"
#define RR_VRIG_AUDIO_RESULT "client.routing.vrig.audio.result"
/* Exported Pulse virtual sound-device channel mode. Device names and
 * virtual-rig slots stay stable when the format is reconfigured. */
#define RR_VRIG_AUDIO_CHANNELS_REQUEST "client.routing.vrig.audio.channels"
typedef struct {
   unsigned slot, channels; /* 1=mono, 2=stereo (default) */
} rr_vrig_audio_channels_request_t;
unsigned rr_vrig_audio_channels(unsigned slot);
bool rr_vrig_audio_enabled(unsigned slot);
/* True only after the virtual PCM endpoints and mixers are running. */
bool rr_vrig_audio_ready(unsigned slot);
void rr_vrig_audio_set_channels(const rr_vrig_audio_channels_request_t *request);

typedef struct {
   unsigned slot;
   bool enabled;
} rr_vrig_audio_request_t;
typedef struct {
   rr_vrig_audio_request_t request;
   bool success;
} rr_vrig_audio_result_t;
void rr_vrig_audio_init(void);
void rr_vrig_audio_shutdown(void);
void rr_vrig_audio_request(const rr_vrig_audio_request_t *request);
#include <rrclient/audio.engine.h>
#define RR_VRIG_PCM_INPUT_MAX 32
/* Thread-safe copy of configured sources, including offline endpoints. */
size_t rr_vrig_rx_sources(unsigned slot, char (*sources)[64], size_t capacity);
bool rr_vrig_rx_wants(const char *source);
#define RR_VRIG_RX_ROUTE "client.routing.vrig.rx.route"
typedef struct {
   unsigned slot;
   char source[64];
   bool connect;
   bool tx; /* false: virtual microphone, true: slot TX mixer */
} rr_vrig_rx_route_t;
size_t rr_vrig_tx_sources(unsigned slot, char (*sources)[64], size_t capacity);
void rr_vrig_rx_request(const rr_vrig_rx_route_t *request);
void rr_vrig_rx_feed(const char *source, const void *pcm, size_t frames, const rr_pcm_stream_format_t *format);
#define RR_VRIG_TX_DESTINATION "client.routing.vrig.tx.destination"
typedef struct {
   unsigned slot;
   char profile[512], rx_uuid[64]; /* empty pair disconnects */
} rr_vrig_tx_destination_t;
bool rr_vrig_tx_destination(unsigned slot, rr_vrig_tx_destination_t *out);
void rr_vrig_tx_destination_request(const rr_vrig_tx_destination_t *request);
#endif
