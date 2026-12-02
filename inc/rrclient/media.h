//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_MEDIA_H
#define RRCLIENT_MEDIA_H

#include <librrprotocol/rrprotocol.h>

/* GTK and other non-core threads request codec changes through the core event domain; never mutate media/channel/audio routes on the GTK thread. */
#define RRCLIENT_MEDIA_CODEC_SELECT_REQUEST "client.media.codec.select.request"
typedef struct {
   char profile[256];
   char codec[5];
   bool is_tx;
} rrclient_media_codec_select_request_t;
void rrclient_media_sync_audio(void);
void rrclient_media_refresh(rrconn_t *connection);
/* Current connection: local confirmed TX feeding this RX resource. */
bool rrclient_media_local_tx(const char *uuid);
/* True only when this RX media resource advertises a matching TX audio channel. */
bool rrclient_media_rx_has_tx(const char *rx_uuid);
/* Core, in the owning connection context. Exact VFO, unambiguous negotiated channel. */
const struct rr_client_media_chan *rrclient_media_tx_for_rx(const char *rx_uuid);
/* Is this RX resource the currently selected, negotiated TX destination? */
bool rrclient_media_rx_is_active_tx(const char *rx_uuid);
/* Whether this RX media channel represents the selected radio's RX endpoint. */
bool rrclient_media_rx_is_active_rx(const char *rx_uuid);
extern void rrclient_media_room_selected(const char *room);
/* Emit cached transmitter-site NMEA for the newly focused rig. */
void rrclient_media_emit_gps_for_room(const char *room);
extern void rrclient_media_room_joined(const char *room);
extern void rrclient_media_room_parted(const char *room);
/* Server-initiated room destruction: clear media locally without unsubscribing deleted UUIDs. */
extern void rrclient_media_room_removed(const char *room);
extern bool rrclient_media_select_codec(rrconn_t *cptr, bool is_tx, const char *codec);
extern bool rrclient_media_select_codec_channel(rrconn_t *cptr, bool is_tx, const char *codec, const char *uuid);
extern bool rrclient_media_subscribe_single_video(void);
bool rrclient_media_video_info(char *uuid, size_t uuid_size, char *profiles, size_t profiles_size);
extern const char *rrclient_media_current_codec(bool is_tx);
/* Resolve a subscribed RX audio channel by wire stream id + codec; returns the codec or NULL for stale/foreign frames. */
extern const char *rrclient_media_rx_codec_for_stream(uint8_t stream, const char codec[4]);
const char *rrclient_media_rx_uuid_for_stream(uint8_t stream, const char codec[4]);
/* The server-owned channel selected for the active VFO and direction. */
struct rr_client_media_chan;
extern const struct rr_client_media_chan *rrclient_media_current_channel(bool is_tx);
extern const struct rr_client_media_chan *rrclient_media_codec_target_channel(bool is_tx);
extern bool cmd_rxcodec(int argc, char **args);
extern bool cmd_txcodec(int argc, char **args);

/* Selected room of the automatic local audio pair. */
void rrclient_media_description(const char *uuid, char *out, size_t capacity);
const char *rrclient_media_active_room(void);
/* Borrow the latest GPS coordinates for a rig room, if a fix is available. */
const char *rrclient_media_rig_coordinates(const char *room);

const char *rrclient_media_vfo_uuid(const char *room, char vfo);
/* Resolve a joined RX-only RTL-SDR room to its independent slice VFO.
 * Only the owning remote room is eligible; no rig VFO fallback is used. */
bool rrclient_media_sdr_vfo(const char *room,char *slice,size_t capacity,
   uint32_t *frequency,uint32_t *center,const char **mode);
bool rrclient_media_sdr_tune(const char *room,uint32_t frequency,
   const char *mode);


#endif
