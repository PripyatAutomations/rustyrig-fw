//
// rrserver/media.c: media channel provisioning
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
// The server owns media provisioning. Shared rigs expose one RX/TX pair
// (VFO_NA); audio.per-vfo opts into a pair per supported VFO. Control VFOs
// remain independent of the audio channel count.
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <librustyaxe/core.h>
#include <librustyaxe/audio.host.h>
#include <rustyrig/audio-device-uri.h>
#include <librustyaxe/transport.h>
#include <librrprotocol/media.health.h>
#include <librrprotocol/rrprotocol.h>
#include <librrprotocol/ws.mediachan.h>
#include <libfwdspmgr/fwdsp-mgr.h>
#include <libfwdspmgr/fwdsp-ctl.h>
#include <rrserver/backend.h>
#include <rrserver/media.h>
#include <rrscript/audio.h>
#include <librustyaxe/event-bus.h>
#include <rrbridge/spectrum.wire.h>
#include "audio.routing.h"
#include <rrclient/audio.engine.h>
#include <rrclient/audio.pulse-profiles.h>
#include <libfwdspmgr/pipeline.recipe.h>
#include <unistd.h>
#include <rrserver/connection.state.h>
#include <rrserver/serial.h>
#include <rrserver/recording.h>
#include <rrserver/bridge.access.h>
#include <rrserver/rig.registry.h>
#include <rrserver/globalstate.h>
extern struct GlobalState rig;
#include <rrserver/cfg.rig.h>
#include <rrserver/ptt.h>

extern time_t now;

struct media_record_log_state {
   char uuid[64];
   bool active;
};
static struct media_record_log_state media_record_logs[MAX_MEDIA_CHANNELS];

static time_t rig_rx_write_warned[MAX_MEDIA_CHANNELS];
static time_t rig_tx_write_warned[MAX_MEDIA_CHANNELS];
static time_t rig_tx_pcm_seen[MAX_MEDIA_CHANNELS];

static bool media_always_record(const struct rr_mediachan *channel) {
   uint32_t mask = channel->vfo == RR_BINFRAME_VFO_NA ? ws_room_vfo_mask(channel->room) : channel->vfo < 26 ? UINT32_C(1) << channel->vfo : 0;

   for (unsigned vfo = 0; vfo < 26; vfo++) {
      if (!(mask & (UINT32_C(1) << vfo))) {
         continue;
      }
      char key[64];
      snprintf(key, sizeof(key), "record.always.vfo_%c", 'a' + vfo);

      if (cfg_get_bool(key, false)) {
         return true;
      }
   }

   return false;
}

// Receiver demand requires a user: joined rig rooms or local/relayed RX
// subscribers. Neither discovery nor always-recording may claim idle hardware.
bool rrserver_media_rx_requested(rr_server_rig_t *radio) {
   if (!radio || !rr_server_rig_backend(radio)) return false;
   if (rrserver_serial_rx_demand(radio)) {
      return true;
   }
   uint8_t index = rr_rig_registry_media_index(rig.rigs, radio);

   if (index == RR_BINFRAME_RIG_NA) {
      return false;
   }

   for (int i = 0; i < MAX_MEDIA_CHANNELS; i++) {
      struct rr_mediachan *channel = &media_channels[i];

      if (!channel->uuid[0] || channel->rig != index || channel->subsystem != RR_BINFRAME_SUBSYS_AUDIO || channel->direction != RR_BINFRAME_DIR_RX) {
         continue;
      }

      /* Joined local users already constitute demand. Avoid a second policy check and a relay query for every channel on every server poll. */
      for (rrconn_t *client = http_client_list; client; client = client->next) {
         if (rrserver_client_is_connected(client) && !client->is_server && media_client_in_channel_room(client, channel)) {
            return true;
         }
      }

      if (ws_media_channel_has_subscribers(channel)) {
         return true;
      }
   }

   return false;
}

/* A saved physical sound-card graph supersedes implicit rig-owned
 * default sources and sinks. Legacy explicitly named pipelines are still
 * honored for operators who intentionally use custom fwdsp recipes. */
static bool graph_owns_physical_audio(void) {
   return rrserver_audio_routing_has_physical_cards();
}
static const char *rig_endpoint(rr_server_rig_t *radio, bool tx, char *buf, size_t len) {
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   char graph_endpoint[256];
   const bool imported = rrserver_audio_routing_endpoint_for_rig(rr_server_rig_id(radio),tx,graph_endpoint,sizeof(graph_endpoint));
   const char *configured = imported ? graph_endpoint : rr_rig_config_get(alias, tx ? "audio.sink" : "audio.source");
   char selected[256];
   /* The patchbay's explicit device choice owns a distinct rig-local
    * worker name. Never overwrite a shared legacy source such as src.pink. */
   if (rrserver_audio_routing_device_for_rig(rr_server_rig_id(radio), !tx, selected, sizeof(selected))) {
      snprintf(buf, len, "%s.%s", tx ? "sink" : "src", alias);
      return buf;
   }
   if (configured && !g_ascii_strcasecmp(configured, "none")) {
      return NULL;
   }
   if (configured && *configured) {
      /* Graph lookups use a stack buffer; never return its address.
       * Copy either graph-owned or legacy endpoint into caller storage. */
      if (!buf || !len || g_strlcpy(buf, configured, len) >= len) {
         Log(LOG_WARN, "routing", "Rig %s: endpoint name exceeds destination buffer", alias ? alias : "(unknown)");
         return NULL;
      }
      return buf;
   }
   /* Only implicit/generated endpoints are retired. An explicitly
    * configured legacy fwdsp pipeline mode must remain usable while the
    * operator migrates, even when other rigs use graph-owned cards. */
   const char *mode = rr_rig_config_get(alias, "audio.pipeline-mode");
   if (!mode || !*mode)
      mode = cfg_get("audio.pipeline-mode");
   if (graph_owns_physical_audio() && (!mode || g_ascii_strcasecmp(mode, "configured")))
      return NULL;
   snprintf(buf, len, "%s.%s", tx ? "sink" : "src", alias);
   return buf;
}

/* Registry tombstones are guarded before any hot-plug capture callback
 * dereferences the rig identity, including legacy 16k callbacks. */
static GMutex server_audio_lock;
static GHashTable *server_audio_hosts;
static GHashTable *server_audio_detached;
static gint server_audio_stopping;
static GHashTable *server_script_sources;
static void rrserver_rig_rx_pcm(const char *name, const void *samples, size_t len, void *user_data) {
   (void)name;
   rr_server_rig_t *radio = user_data;
   if (!radio || g_atomic_int_get(&server_audio_stopping)) {
      return;
   }
   /* A callback may outlive a hot-removed bridge. Never read the UUID
    * until the registry's mixer-host tombstone has been checked. */
   g_mutex_lock(&server_audio_lock);
   gboolean attached = !g_atomic_int_get(&server_audio_stopping) && (!server_audio_detached || !g_hash_table_contains(server_audio_detached, radio));
   gboolean enabled = attached && rrserver_audio_routing_current_rig(rr_server_rig_id(radio)).capture_to_rx;
   g_mutex_unlock(&server_audio_lock);
   if (enabled) {
      rrserver_media_rx_pcm(radio, samples, len);
   }
}

/* The server's admitted talker owns one rig/VFO. Shared RX follows that rig's TX. */
static bool media_rx_has_talker(rr_server_rig_t *radio, const struct rr_mediachan *channel) {
   rrconn_t *talker = whos_talking();

   return radio && rig.ptt_rig == radio && talker && (channel->vfo == RR_BINFRAME_VFO_NA || talker->ptt_vfo == 'A' + channel->vfo);
}

static void media_feed_rx(rr_server_rig_t *radio, const void *samples, size_t len, bool talkback) {
   uint8_t index = rr_rig_registry_media_index(rig.rigs, radio);

   for (int i = 0; i < MAX_MEDIA_CHANNELS; i++) {
      struct rr_mediachan *channel = &media_channels[i];

      if (!channel->uuid[0] || channel->subsystem != RR_BINFRAME_SUBSYS_AUDIO || channel->direction != RR_BINFRAME_DIR_RX || channel->rig != index ||
          !channel->codec[0] || index == RR_BINFRAME_RIG_NA) {
         continue;
      }

      /* Keep capture draining; select samples at the PCM hub, never pause the input. */
      if (media_rx_has_talker(radio, channel) != talkback) {
         continue;
      }

      /* Tone and pink test codecs generate their own source in fwdsp. They must not also be fed from the rig PCM hub. */
      if (channel->codec[3] == 'T' || channel->codec[3] == 'P') {
         continue;
      }

      if (!ws_media_channel_has_subscribers(channel) && !media_always_record(channel)) {
         continue;
      }

      /* A channel can become active before its codec-select event has finished (and a child can also have exited between two PCM ticks). Make the encoder
       * lookup self-healing here.  This is deliberately limited to subscribed/always-recorded channels, so an idle VFO does not start a fwdsp process merely
       * because the PCM source is running.
       */
      if (!fwdsp_find_channel_instance(channel->codec, true, channel->uuid)) {
         if (fwdsp_codec_start(channel->codec, true, channel->uuid) < 0 &&
             (rig_rx_write_warned[i] == 0 || now < rig_rx_write_warned[i] || now - rig_rx_write_warned[i] >= 5)) {
            rig_rx_write_warned[i] = now;
            char description[512];
            Log(LOG_WARN, "pcm.hub", "Unable to start %s.tx for channel %s", channel->codec,
                media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));
         }
      }

      if (!fwdsp_write_channel_samples(channel->codec, true, channel->uuid, samples, len) &&
          (rig_rx_write_warned[i] == 0 || now < rig_rx_write_warned[i] || now - rig_rx_write_warned[i] >= 5)) {
         rig_rx_write_warned[i] = now;
         char description[512];
         Log(LOG_WARN, "pcm.hub", "Unable to feed %s PCM to %s.tx for channel %s", talkback ? "talkback" : "rig RX", channel->codec,
             media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));
      }
   }
}

/* Runtime adapter for the rig's tx.codec block. Existing fwdsp
 * subscriber fan-out remains the single encoder implementation. */
static void server_codec_tx_pcm(rr_server_rig_t *radio, const void *pcm, size_t bytes, bool talkback) {
   if (!radio || !pcm || !bytes || (bytes & 1u)) {
      return;
   }
   char id[128];
   rr_audio_route_port_descriptor_t port;
   if (!rr_audio_route_transport_id(rr_server_rig_id(radio), id, sizeof(id)) || !rr_audio_route_transport_port_at(id, false, &port) || port.output ||
       port.rate_hz != 16000) {
      return;
   }
   media_feed_rx(radio, pcm, bytes, talkback);
}

/* Same headless 16 kHz PCM mixer used in rrclient. Each rig has its own
 * stream/clock; no two radios are ever mixed accidentally.  The execution
 * host owns endpoints and the server owns graph state. */
typedef struct {
   rr_server_rig_t *radio;
   rr_audio_engine_t *engine;        /* RX 16k PCM bus; fwdsp codecs remain 16k */
   rr_audio_engine_t *transport_mix; /* capture and ordinary 16k sources -> one fwdsp feed */
   rr_audio_engine_t *aux_mix;       /* ordinary 16k PCM consumer/mixer; modem adapter is one endpoint */
   rr_audio_engine_t *rx_hq;         /* Native-rate RX sound-card mixer */
   volatile gint graph_capture_mask; /* Active graph microphone destination L/R */
   rr_audio_engine_t *tx_hq;         /* 16k TX sources -> native sound-card rate */
   unsigned hq_rate;
   unsigned playback_channels; /* Native device output width, 2/4/6/8 */
   unsigned playback_left_channel, playback_right_channel;
   bool tx_native, graph_playback;
   int capture_side;
   char rx_endpoint[128], tx_endpoint[128];
   char capture_device[256], playback_device[256];
   rr_audio_host_endpoint_t *native_rx, *native_tx;
   GMutex sink_lock;
   int sink_fd;
   gint64 tx_submit_warned_us;
} rr_server_audio_host_t;
/* A physical sound-card node owns ONE fwdsp playback worker and one
 * native-rate clock, regardless of how many rigs feed its speaker pins.
 * Rig callbacks only publish per-lane PCM; the sink thread mixes and
 * writes precisely one interleaved frame per device clock tick. */
static bool server_audio_use_engine;
static unsigned server_audio_rate(rr_server_rig_t *radio);

/* One physical stereo capture client, owned by fwdsp, fans out to mono rigs. */
typedef struct {
   char uuid[64];
   unsigned side;
} shared_rx_lane_t;
typedef struct {
   char device[256], worker[80];
   unsigned rate;
   rr_pipeline_backend_t backend;
   GPtrArray *lanes;
   rr_audio_host_endpoint_t *native;
   bool observed_ready;
} shared_rx_card_t;
static GPtrArray *shared_rx_cards;
/* Independent graph capture cards are unrelated to per-rig hardware
 * backends. The card exists once, and its lanes feed selected HQ mixers. */
typedef struct {
   char rig_uuid[64], stream_id[48];
   unsigned source_channel, target_channel, gain_percent;
} rr_graph_capture_lane_t;
typedef struct {
   char name[256];
   unsigned rate, channels;
   GPtrArray *lanes; /* rr_graph_capture_lane_t */
   rr_audio_host_endpoint_t *native;
   bool observed_ready, first_pcm_logged, mixer_rejection_warned;
   uint64_t pcm_buffers, nonzero_buffers, pcm_frames, nonzero_frames;
   uint64_t mixer_admitted_frames, mixer_rejected_frames;
} rr_graph_capture_t;
static GPtrArray *graph_captures;
static rr_server_audio_host_t *server_audio_host_get_locked(rr_server_rig_t *);
static void server_audio_sync_rx_gains(rr_server_audio_host_t *);
static bool graph_capture_connected(const char *uuid);
static int shared_rx_side(rr_server_rig_t *radio) {
   int graph = rrserver_audio_routing_capture_channel(rr_server_rig_id(radio));
   if (graph >= 0) {
      return graph;
   }
   return rr_rig_config_get_int(rr_rig_registry_alias(rig.rigs, radio), "audio.capture-channel", -1);
}
static bool shared_rx_enabled(rr_server_rig_t *radio) {
   /* The old rig-owned card fan-out is retired. Independently wired
    * graph cards provide the same stereo fan-out through native PCM. */
   (void)radio;
   return false;
}
static void shared_rx_pcm(const char *name, const void *pcm, size_t bytes, void *user) {
   (void)name;
   shared_rx_card_t *card = user;
   if (!card || !pcm || (bytes & 3u) || g_atomic_int_get(&server_audio_stopping)) {
      return;
   }
   const size_t frames = bytes / 4u;
   if (!frames || frames > 4800u) {
      return;
   }
   const int16_t *source = pcm;
   int16_t *selected = g_new(int16_t, frames * 2u);
   g_mutex_lock(&server_audio_lock);
   for (guint i = 0; i < card->lanes->len; i++) {
      shared_rx_lane_t *lane = g_ptr_array_index(card->lanes, i);
      rr_server_rig_t *radio = rr_rig_registry_find_uuid(rig.rigs, lane->uuid);
      if (!radio || (server_audio_detached && g_hash_table_contains(server_audio_detached, radio)) ||
          !rrserver_audio_routing_current_rig(lane->uuid).capture_to_rx) {
         continue;
      }
      rr_server_audio_host_t *host = server_audio_host_get_locked(radio);
      if (!host || host->hq_rate != card->rate || !host->rx_hq) {
         continue;
      }
      if (!rr_audio_channels_capture_lane_s16(selected, source, frames, lane->side)) {
         continue;
      }
      server_audio_sync_rx_gains(host);
      rr_audio_engine_push_pcm(host->rx_hq, "soundcard.rx", selected, frames);
   }
   g_mutex_unlock(&server_audio_lock);
   g_free(selected);
}
static void shared_rx_stop(void) {
   GPtrArray *cards = shared_rx_cards;
   shared_rx_cards = NULL;
   if (!cards) {
      return;
   }
   for (guint i = 0; i < cards->len; i++) {
      shared_rx_card_t *card = g_ptr_array_index(cards, i);
      if (card->native) {
         rr_audio_host_endpoint_close(card->native);
         card->native = NULL;
      } else if (card->worker[0]) {
         fwdsp_processor_stop(card->worker);
      }
      g_ptr_array_free(card->lanes, TRUE);
      g_free(card);
   }
   g_ptr_array_free(cards, TRUE);
}
static bool shared_rx_collect(rr_server_rig_t *radio, void *userdata) {
   if (!shared_rx_enabled(radio)) {
      return false;
   }
   GPtrArray *cards = userdata;
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   char override[256];
   const char *device = rrserver_audio_routing_device_for_rig(rr_server_rig_id(radio), true, override, sizeof(override))
                           ? override
                           : rr_rig_config_get(alias, "audio.capture-device");
   if (!device || !*device) {
      device = "default";
   }
   const unsigned rate = server_audio_rate(radio);
   const char *backend = rr_rig_config_get(alias, "audio.device-backend");
   if (!backend || !*backend) {
      backend = cfg_get("audio.device-backend");
   }
   /* An explicit device prefix wins over the rig's default backend. */
   const bool explicit_alsa = g_str_has_prefix(device, "alsa:") || g_str_has_prefix(device, "alsa://");
   const bool explicit_pulse = g_str_has_prefix(device, "pulse:") || g_str_has_prefix(device, "pulse://");
   const rr_pipeline_backend_t backend_type = explicit_alsa                                       ? RR_PIPELINE_BACKEND_ALSA
                                              : explicit_pulse                                    ? RR_PIPELINE_BACKEND_PULSE
                                              : (backend && !g_ascii_strcasecmp(backend, "alsa")) ? RR_PIPELINE_BACKEND_ALSA
                                                                                                  : RR_PIPELINE_BACKEND_PULSE;
   shared_rx_card_t *card = NULL;
   for (guint i = 0; i < cards->len; i++) {
      shared_rx_card_t *item = g_ptr_array_index(cards, i);
      if (item->rate == rate && item->backend == backend_type && !strcmp(item->device, device)) {
         card = item;
         break;
      }
   }
   if (!card) {
      card = g_new0(shared_rx_card_t, 1);
      g_strlcpy(card->device, device, sizeof(card->device));
      card->rate = rate;
      card->backend = backend_type;
      card->lanes = g_ptr_array_new_with_free_func(g_free);
      g_ptr_array_add(cards, card);
   }
   shared_rx_lane_t *lane = g_new0(shared_rx_lane_t, 1);
   g_strlcpy(lane->uuid, rr_server_rig_id(radio), sizeof(lane->uuid));
   lane->side = (unsigned)shared_rx_side(radio);
   g_ptr_array_add(card->lanes, lane);
   return false;
}
static bool shared_rx_start(void) {
   GPtrArray *cards = g_ptr_array_new();
   shared_rx_cards = cards;
   rr_rig_registry_foreach(rig.rigs, shared_rx_collect, cards);
   for (guint i = 0; i < cards->len; i++) {
      shared_rx_card_t *card = g_ptr_array_index(cards, i);
      char *id = g_strdup_printf("%u:%s:%u", card->backend, card->device, card->rate);
      char *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, id, -1);
      g_snprintf(card->worker, sizeof(card->worker), "src.graph.%.16s", digest);
      g_free(id);
      g_free(digest);
      const char *backend = card->backend == RR_PIPELINE_BACKEND_ALSA ? "alsa" : "pulse";
      const char *name = card->device;
      if (g_str_has_prefix(name, "alsa://")) {
         name += 7;
      } else if (g_str_has_prefix(name, "pulse://")) {
         name += 8;
      } else if (g_str_has_prefix(name, "alsa:")) {
         name += 5;
      } else if (g_str_has_prefix(name, "pulse:")) {
         name += 6;
      }
      if (!*name || !strcmp(name, "default")) {
         name = NULL;
      }
      const rr_audio_host_pcm_format_t format = {.sample_rate = card->rate, .channels = 2};
      char dsp_name[32];
      g_snprintf(dsp_name, sizeof(dsp_name), "rrserver-card%u", i);
      card->native = rr_audio_host_endpoint_new_named(backend, name, RR_AUDIO_HOST_CAPTURE, &format, dsp_name);
      const bool ok = card->native != NULL;
      if (!ok) {
         Log(LOG_WARN, "audio.device", "Shared capture %s: failed opening %s device '%s' at %u Hz / 2 channels",
             card->device, backend, name ? name : "default", card->rate);
         shared_rx_stop();
         return false;
      }
      Log(LOG_INFO, "audio.device", "Shared capture %s: %s worker created for '%s' at %u Hz / 2 channels; physical open pending",
          card->device, backend, name ? name : "default", card->rate);
   }
   return true;
}
/* The RustyAxe device worker never calls a mixer. Drain its bounded
 * capture queue here on the server core context and fan out independent
 * source channels into each explicitly wired rig's HQ L/R mixer lane. */
static void graph_capture_pcm(const int16_t *pcm, size_t frames, void *userdata) {
   rr_graph_capture_t *capture = userdata;
   if (!capture || !pcm || !frames || frames > 4096 || !capture->channels ||
       capture->channels > RR_AUDIO_MAX_DEVICE_CHANNELS || g_atomic_int_get(&server_audio_stopping)) {
      return;
   }
   if (!capture->first_pcm_logged) {
      capture->first_pcm_logged = true;
      Log(LOG_INFO, "audio.device", "SrvRouting capture %s: first %zu PCM frames from physical card; %u rig lane(s)",
          capture->name, frames, capture->lanes->len);
   }
   capture->pcm_buffers++;
   capture->pcm_frames += frames;
   uint64_t nonzero_frames = 0;
   for (size_t n = 0; n < frames; n++) {
      for (unsigned channel = 0; channel < capture->channels; channel++) {
         if (pcm[n * capture->channels + channel]) {
            nonzero_frames++;
            break;
         }
      }
   }
   capture->nonzero_frames += nonzero_frames;
   if (nonzero_frames) {
      capture->nonzero_buffers++;
   }
   int16_t *mono = g_new(int16_t, frames);
   bool buffer_admitted = false, buffer_rejected = false;
   g_mutex_lock(&server_audio_lock);
   for (guint i = 0; i < capture->lanes->len; i++) {
      const rr_graph_capture_lane_t *lane = g_ptr_array_index(capture->lanes, i);
      rr_server_rig_t *radio = rr_rig_registry_find_uuid(rig.rigs, lane->rig_uuid);
      if (!radio || (server_audio_detached && g_hash_table_contains(server_audio_detached, radio))) {
         capture->mixer_rejected_frames += frames;
         buffer_rejected = true;
         continue;
      }
      rr_server_audio_host_t *host = server_audio_host_get_locked(radio);
      if (!host || !host->rx_hq) {
         capture->mixer_rejected_frames += frames;
         buffer_rejected = true;
         continue;
      }
      for (size_t n = 0; n < frames; n++) {
         gint sample = (gint)pcm[n * capture->channels + lane->source_channel];
         mono[n] = (int16_t)CLAMP(sample * (gint)lane->gain_percent / 100, -32768, 32767);
      }
      server_audio_sync_rx_gains(host);
      if (rr_audio_engine_push_pcm(host->rx_hq, lane->stream_id, mono, frames)) {
         capture->mixer_admitted_frames += frames;
         buffer_admitted = true;
      } else {
         capture->mixer_rejected_frames += frames;
         buffer_rejected = true;
      }
   }
   g_mutex_unlock(&server_audio_lock);
   g_free(mono);
   if (buffer_rejected && !capture->mixer_rejection_warned) {
      Log(LOG_WARN, "audio.graph.cap",
          "SrvRouting capture %s: one or more rig RX lanes rejected PCM (%zu frames, %u lane(s)); "
          "check rig RX wiring and mixer stream formats",
          capture->name, frames, capture->lanes->len);
      capture->mixer_rejection_warned = true;
   } else if (!buffer_rejected && buffer_admitted && capture->mixer_rejection_warned) {
      Log(LOG_INFO, "audio.graph.cap", "SrvRouting capture %s: rig RX mixer admission recovered", capture->name);
      capture->mixer_rejection_warned = false;
   }
}
static void graph_capture_stop(void) {
   GPtrArray *old = graph_captures;
   graph_captures = NULL;
   if (!old) {
      return;
   }
   for (guint i = 0; i < old->len; i++) {
      rr_graph_capture_t *card = g_ptr_array_index(old, i);
      rr_audio_host_endpoint_close(card->native);
      card->native = NULL;
      g_mutex_lock(&server_audio_lock);
      for (guint n = 0; n < card->lanes->len; n++) {
         rr_graph_capture_lane_t *edge = g_ptr_array_index(card->lanes, n);
         rr_server_rig_t *radio = rr_rig_registry_find_uuid(rig.rigs, edge->rig_uuid);
         rr_server_audio_host_t *host = radio && server_audio_hosts ? g_hash_table_lookup(server_audio_hosts, radio) : NULL;
         if (host && host->rx_hq) {
            rr_audio_engine_remove_stream(host->rx_hq, edge->stream_id);
         }
      }
      g_mutex_unlock(&server_audio_lock);
      g_ptr_array_unref(card->lanes);
      g_free(card);
   }
   /* One wired mic lane should be full-level, not half-level. Reset the
    * lane mask when graph sources leave, before new streams are added. */
   g_mutex_lock(&server_audio_lock);
   if (server_audio_hosts) {
      GHashTableIter iter;
      gpointer value;
      g_hash_table_iter_init(&iter, server_audio_hosts);
      while (g_hash_table_iter_next(&iter, NULL, &value)) {
         rr_server_audio_host_t *host = value;
         g_atomic_int_set(&host->graph_capture_mask, 0);
      }
   }
   g_mutex_unlock(&server_audio_lock);
   g_ptr_array_unref(old);
}
static bool graph_capture_start(void) {
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   if (!rrserver_audio_routing_sink_snapshot(doc)) {
      g_free(doc);
      return false;
   }
   GPtrArray *fresh = g_ptr_array_new();
   bool ok = true;
   for (unsigned i = 0; i < doc->capture_count && ok; i++) {
      const rr_audio_route_capture_node_t *node = &doc->captures[i];
      unsigned count = 0;
      for (unsigned e = 0; e < doc->capture_edge_count; e++) {
         if (doc->capture_edges[e].capture_index == i) {
            count++;
         }
      }
      if (!count) {
         Log(LOG_INFO, "routing", "Capture %s: saved but not connected to any rig RX input (worker intentionally inactive)", node->name);
         continue;
      }
      if (!server_audio_use_engine) {
         Log(LOG_WARN, "routing", "Capture %s has %u RX edge(s), but audio.routing.use-engine is disabled",
             node->name, count);
         ok = false;
         break;
      }
      rr_graph_capture_t *card = g_new0(rr_graph_capture_t, 1);
      g_strlcpy(card->name, node->name, sizeof(card->name));
      card->rate = node->sample_rate_hz;
      card->channels = node->channels;
      card->lanes = g_ptr_array_new_with_free_func(g_free);
      for (unsigned e = 0; e < doc->capture_edge_count; e++) {
         const rr_audio_route_capture_edge_t *source = &doc->capture_edges[e];
         if (source->capture_index != i) {
            continue;
         }
         rr_server_rig_t *radio = rr_rig_registry_find_uuid(rig.rigs, source->rig_uuid);
         if (!radio) {
            Log(LOG_WARN, "routing", "Capture %s: rig %s is missing", card->name, source->rig_uuid);
            ok = false;
            break;
         }
         rr_graph_capture_lane_t *edge = g_new0(rr_graph_capture_lane_t, 1);
         g_strlcpy(edge->rig_uuid, source->rig_uuid, sizeof(edge->rig_uuid));
         g_snprintf(edge->stream_id, sizeof(edge->stream_id), "graph.capture.%u.%u", i, e);
         edge->source_channel = source->source_channel;
         edge->target_channel = source->target_channel;
         edge->gain_percent = source->gain_percent;
         const rr_pcm_stream_format_t fmt = {.sample_rate_hz = card->rate, .channels = 1, .format = RR_PCM_S16LE};
         g_mutex_lock(&server_audio_lock);
         rr_server_audio_host_t *host = server_audio_host_get_locked(radio);
         const bool disabled = !rr_server_rig_backend(radio);
         const bool wired = disabled || (host && host->rx_hq && rr_audio_engine_add_stream_format(host->rx_hq, edge->stream_id, &fmt) &&
                            rr_audio_engine_route(host->rx_hq, edge->stream_id, edge->target_channel ? 'R' : 'L'));
         if (wired && host) {
            g_atomic_int_or(&host->graph_capture_mask, (gint)(1u << edge->target_channel));
         }
         g_mutex_unlock(&server_audio_lock);
         if (!wired) {
            Log(LOG_WARN, "routing", "Capture %s: cannot wire rig %s", card->name, source->rig_uuid);
            g_free(edge);
            ok = false;
            break;
         }
         g_ptr_array_add(card->lanes, edge);
      }
      if (ok) {
         const char *device = NULL;
         const bool alsa = !strcmp(rr_audio_device_uri_backend(card->name, &device), "alsa");
         if (!device || !*device || !strcmp(device, "default")) {
            device = NULL;
         }
         const rr_audio_host_pcm_format_t fmt = {.sample_rate = card->rate, .channels = card->channels};
         char dsp_name[32];
         g_snprintf(dsp_name, sizeof(dsp_name), "rrserver-card%u", i);
         const char *provider = alsa ? "alsa" : "pulse";
         if (!rr_audio_host_available(provider)) {
            Log(LOG_WARN, "audio.device",
                "Capture %s: %s provider not registered (cached inventory does not mean it is loaded); "
                "check librustyaxe audio module load and rrserver runtime user", card->name, provider);
         }
         card->native = rr_audio_host_endpoint_new_named(provider, device, RR_AUDIO_HOST_CAPTURE, &fmt, dsp_name);
         if (!card->native) {
            Log(LOG_WARN, "routing",
                "Capture %s: failed opening %s device '%s' at %u Hz / %u channel(s) with %u RX edge(s); "
                "check server audio session, permissions, format, and exclusive-device contention",
                card->name, provider, device ? device : "default", card->rate, card->channels, count);
            ok = false;
         } else {
            Log(LOG_INFO, "routing", "Capture %s: queued %s device '%s' open at %u Hz / %u channel(s), %u RX edge(s); awaiting physical readiness",
                card->name, provider, device ? device : "default", card->rate, card->channels, count);
         }
      }
      g_ptr_array_add(fresh, card); /* also clean up partially wired cards */
   }
   g_free(doc);
   graph_captures = fresh;
   if (!ok) {
      graph_capture_stop();
   }
   return ok;
}
static void server_audio_native_hosts_poll(void);
static void native_shared_rx_pcm(const int16_t *pcm, size_t frames, void *user) {
   shared_rx_card_t *card = user;
   shared_rx_pcm(NULL, pcm, frames * 2 * sizeof(*pcm), card);
}
void rrserver_media_host_audio_poll(void) {
   /* Called on the server core tick, never on a host device thread. */
   for (guint i = 0; graph_captures && i < graph_captures->len; i++) {
      rr_graph_capture_t *card = g_ptr_array_index(graph_captures, i);
      if (card->native) {
         const bool ready = rr_audio_host_endpoint_ready(card->native);
         if (ready != card->observed_ready) {
            Log(ready ? LOG_INFO : LOG_WARN, "audio.device", "SrvRouting capture %s physical device %s",
                card->name, ready ? "ready" : "disconnected; retrying");
            card->observed_ready = ready;
         }
         rr_audio_host_endpoint_drain(card->native, graph_capture_pcm, card, 8);
      }
   }
   for (guint i = 0; shared_rx_cards && i < shared_rx_cards->len; i++) {
      shared_rx_card_t *card = g_ptr_array_index(shared_rx_cards, i);
      if (card->native) {
         const bool ready = rr_audio_host_endpoint_ready(card->native);
         if (ready != card->observed_ready) {
            Log(ready ? LOG_INFO : LOG_WARN, "audio.device", "Shared capture %s physical device %s",
                card->device, ready ? "ready" : "disconnected; retrying");
            card->observed_ready = ready;
         }
         rr_audio_host_endpoint_drain(card->native, native_shared_rx_pcm, card, 8);
      }
   }
   server_audio_native_hosts_poll();
}
typedef struct {
   char rig_uuid[64];
   unsigned source_channel, sink_channel, gain_percent;
   int16_t *samples; /* 20ms mono at the physical card clock */
   bool ready;
} rr_graph_sink_lane_t;
typedef struct {
   GMutex lock;
   GThread *thread;
   bool stopping;
   unsigned rate, channels, frames, lane_count;
   int fd;
   rr_audio_host_endpoint_t *native;
   char worker[80];
   rr_graph_sink_lane_t *lanes;
   bool observed_ready;
} rr_graph_sink_t;
static GMutex graph_sinks_lock;
static GPtrArray *graph_sinks;

static gpointer graph_sink_clock(gpointer data) {
   rr_graph_sink_t *sink = data;
   const size_t samples = (size_t)sink->frames * sink->channels;
   int16_t *output = g_new0(int16_t, samples);
   rr_audio_channel_edge_t *edges = g_new0(rr_audio_channel_edge_t, MAX(sink->lane_count, 1u));
   gint64 next = g_get_monotonic_time();
   while (true) {
      gint64 now = g_get_monotonic_time();
      if (now < next) {
         g_usleep((gulong)(next - now));
      }
      next += 20000;
      now = g_get_monotonic_time();
      if (next < now - 20000) {
         next = now + 20000;
      }
      g_mutex_lock(&sink->lock);
      if (sink->native) {
         const bool ready = rr_audio_host_endpoint_ready(sink->native);
         if (ready != sink->observed_ready) {
            Log(ready ? LOG_INFO : LOG_WARN, "audio.device", "SrvRouting playback worker %s physical device %s",
                sink->worker, ready ? "ready" : "disconnected; retrying");
            sink->observed_ready = ready;
         }
      }
      if (sink->stopping) {
         g_mutex_unlock(&sink->lock);
         break;
      }
      for (unsigned i = 0; i < sink->lane_count; i++) {
         rr_graph_sink_lane_t *lane = &sink->lanes[i];
         if (!lane->ready) {
            memset(lane->samples, 0, sink->frames * sizeof(int16_t));
         }
         lane->ready = false;
         edges[i] = (rr_audio_channel_edge_t){
            .pcm = lane->samples, .source_channels = 1, .source_channel = 0, .sink_channel = lane->sink_channel, .gain_percent = lane->gain_percent};
      }
      const bool mixed = rr_audio_channels_mix_s16(output, sink->frames, sink->channels, edges, sink->lane_count);
      g_mutex_unlock(&sink->lock);
      const bool submitted = mixed && (sink->native ? rr_audio_host_endpoint_submit(sink->native, output, sink->frames)
                                                    : (sink->fd >= 0 && fwdsp_pcm_write_fd(sink->fd, output, samples * sizeof(int16_t))));
      if (!submitted) {
         Log(LOG_WARN, "audio.device", "Graph playback worker stopped: %s (rate=%u Hz, channels=%u, native=%s, fd=%d)",
             mixed ? "PCM device write failed or disconnected" : "PCM channel mix failed",
             sink->rate, sink->channels, sink->native ? "yes" : "no", sink->fd);
         if (sink->fd >= 0) {
            close(sink->fd);
            sink->fd = -1;
         }
         break;
      }
   }
   g_free(edges);
   g_free(output);
   return NULL;
}

static void graph_sink_stop(rr_graph_sink_t *sink) {
   if (!sink) {
      return;
   }
   g_mutex_lock(&sink->lock);
   sink->stopping = true;
   g_mutex_unlock(&sink->lock);
   if (sink->thread) {
      g_thread_join(sink->thread);
   }
   if (sink->fd >= 0) {
      close(sink->fd);
   }
   rr_audio_host_endpoint_close(sink->native);
   sink->native = NULL;
   if (sink->worker[0] && sink->fd >= 0) {
      fwdsp_processor_stop(sink->worker);
   }
   for (unsigned i = 0; i < sink->lane_count; i++) {
      g_free(sink->lanes[i].samples);
   }
   g_free(sink->lanes);
   g_mutex_clear(&sink->lock);
   g_free(sink);
}

/* A virtual sound-device block owns real Pulse/PipeWire sink/source
 * objects, unlike the rrserver-dspN *client stream labels* used by physical
 * endpoints. No local GUI/device is involved: this runs on rrserver.
 * The three modules mirror the already-established rrclient-vrig export:
 * app playback -> TX sink monitor -> patchbay capture,
 * patchbay playback -> internal RX sink -> public RX recording source.
 * This does not grant PTT or create an implicit radio connection. */
typedef struct {
   bool active;
   uint32_t module[3];
} rr_server_virtual_device_t;
static rr_server_virtual_device_t server_virtual_devices[RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES];
static bool server_virtual_device_stop(unsigned slot) {
   if (slot >= RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES || !server_virtual_devices[slot].active)
      return true;
   rr_server_virtual_device_t *v = &server_virtual_devices[slot];
   for (int i = 2; i >= 0; i--) {
      if (v->module[i] != UINT32_MAX) {
         if (!rr_audio_host_unload_virtual("pulse", v->module[i])) {
            Log(LOG_WARN, "audio.virtual", "Could not release rrserver-dsp%u Pulse module %u", slot, v->module[i]);
            return false;
         }
         v->module[i] = UINT32_MAX;
      }
   }
   v->active = false;
   return true;
}
static bool server_virtual_device_start(unsigned slot) {
   if (slot >= RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES)
      return false;
   rr_server_virtual_device_t *v = &server_virtual_devices[slot];
   if (v->active)
      return true;
   if (!rr_audio_host_available("pulse")) {
      Log(LOG_WARN, "audio.virtual", "rrserver-dsp%u requires the server's Pulse/PipeWire backend; ALSA physical cards remain independent", slot);
      return false;
   }
   char tx[64], rx[64], public_rx[64], args[512];
   g_snprintf(tx, sizeof(tx), "rrserver-dsp%u-tx", slot);
   g_snprintf(rx, sizeof(rx), "rrserver-dsp%u-rx-internal", slot);
   g_snprintf(public_rx, sizeof(public_rx), "rrserver-dsp%u-rx", slot);
   for (unsigned i = 0; i < 3; i++)
      v->module[i] = UINT32_MAX;
   for (unsigned i = 0; i < 3; i++) {
      const char *module = i == 2 ? "module-remap-source" : "module-null-sink";
      if (i == 2)
         g_snprintf(args, sizeof(args), "master=%s.monitor source_name=%s source_properties=device.description=%s", rx, public_rx, public_rx);
      else
         g_snprintf(args, sizeof(args),
                    "sink_name=%s rate=48000 channels=2 channel_map=front-left,front-right sink_properties=device.description=%s",
                    i ? rx : tx, i ? rx : tx);
      if (!rr_audio_host_load_virtual("pulse", module, args, &v->module[i])) {
         Log(LOG_WARN, "audio.virtual", "rrserver-dsp%u: could not create %s; rolling back partial export", slot, module);
         for (int j = (int)i - 1; j >= 0; j--)
            if (v->module[j] != UINT32_MAX)
               (void)rr_audio_host_unload_virtual("pulse", v->module[j]);
         return false;
      }
   }
   v->active = true;
   Log(LOG_INFO, "audio.virtual", "Exported rrserver-dsp%u: application playback=%s, recording=%s", slot, tx, public_rx);
   return true;
}
static bool server_virtual_devices_sync(void) {
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   if (!doc || !rrserver_audio_routing_sink_snapshot(doc)) {
      g_free(doc);
      return false;
   }
   bool needed[RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES] = {false}, ok = true;
   for (unsigned i = 0; i < doc->capture_count; i++)
      if (doc->captures[i].virtual_slot > 0 && doc->captures[i].virtual_slot <= RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES)
         needed[doc->captures[i].virtual_slot - 1u] = true;
   g_free(doc);
   /* Start desired exports first. Removing a block only unloads that
    * process-owned module; never unload arbitrary user-installed modules. */
   for (unsigned i = 0; i < RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES; i++)
      if (needed[i] && !server_virtual_device_start(i))
         ok = false;
   for (unsigned i = 0; i < RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES; i++)
      if (!needed[i] && !server_virtual_device_stop(i))
         ok = false;
   return ok;
}
static void server_virtual_devices_shutdown(void) {
   for (unsigned i = 0; i < RR_AUDIO_ROUTE_MAX_VIRTUAL_DEVICES; i++)
      (void)server_virtual_device_stop(i);
}
static void graph_sinks_stop(void) {
   g_mutex_lock(&graph_sinks_lock);
   GPtrArray *old = graph_sinks;
   graph_sinks = NULL;
   g_mutex_unlock(&graph_sinks_lock);
   if (!old) {
      return;
   }
   for (guint i = 0; i < old->len; i++) {
      graph_sink_stop(g_ptr_array_index(old, i));
   }
   g_ptr_array_unref(old);
}

/* Report actual worker-open state to the remote SrvRouting rig inspector.
 * A graph edge is configured but NOT ready until the native backend opens.
 * Keep physical endpoint ownership on this side of the media boundary. */
bool rrserver_media_audio_rig_device_ready(const char *uuid, bool capture, bool *ready, bool *failed) {
   if (!uuid || !*uuid || !ready || !failed) return false;
   bool found = false, all_ready = true, any_failed = false;
   if (capture) {
      for (guint i = 0; graph_captures && i < graph_captures->len; i++) {
         const rr_graph_capture_t *card = g_ptr_array_index(graph_captures, i);
         for (guint n = 0; n < card->lanes->len; n++) {
            const rr_graph_capture_lane_t *edge = g_ptr_array_index(card->lanes, n);
            if (!g_ascii_strcasecmp(edge->rig_uuid, uuid)) {
               found = true;
               all_ready = all_ready && rr_audio_host_endpoint_ready(card->native);
               any_failed |= rr_audio_host_endpoint_failed(card->native);
               break;
            }
         }
      }
   } else {
      g_mutex_lock(&graph_sinks_lock);
      for (guint i = 0; graph_sinks && i < graph_sinks->len; i++) {
         const rr_graph_sink_t *sink = g_ptr_array_index(graph_sinks, i);
         for (unsigned n = 0; n < sink->lane_count; n++) {
            if (!g_ascii_strcasecmp(sink->lanes[n].rig_uuid, uuid)) {
               found = true;
               all_ready = all_ready && rr_audio_host_endpoint_ready(sink->native);
               any_failed |= rr_audio_host_endpoint_failed(sink->native);
               break;
            }
         }
      }
      g_mutex_unlock(&graph_sinks_lock);
   }
   *ready = found && all_ready;
   *failed = found && any_failed;
   return found;
}

static bool graph_sinks_start(void) {
   rr_audio_route_document_t *document = g_new0(rr_audio_route_document_t, 1);
   if (!rrserver_audio_routing_sink_snapshot(document)) {
      g_free(document);
      return false;
   }
   GPtrArray *fresh = g_ptr_array_new();
   bool ok = true;
   for (unsigned i = 0; i < document->sink_count && ok; i++) {
      const rr_audio_route_sink_node_t *node = &document->sinks[i];
      unsigned count = 0;
      for (unsigned e = 0; e < document->sink_edge_count; e++) {
         if (document->sink_edges[e].sink_index == i) {
            count++;
         }
      }
      if (!count) {
         continue;
      } /* Selecting a card does not open it. */
      for (unsigned e = 0; e < document->sink_edge_count; e++) {
         const rr_audio_route_sink_edge_t *edge = &document->sink_edges[e];
         if (edge->sink_index != i) {
            continue;
         }
         rr_server_rig_t *radio = rr_rig_registry_find_uuid(rig.rigs, edge->rig_uuid);
         if (!radio || server_audio_rate(radio) != node->sample_rate_hz) {
            Log(LOG_WARN, "routing",
                "Graph sound card %s: missing rig or source clock mismatch "
                "for %s; native speaker edges require matching HQ rates",
                node->name, edge->rig_uuid);
            ok = false;
            break;
         }
      }
      if (!ok) {
         break;
      }
      if (!server_audio_use_engine) {
         ok = false;
         break;
      }
      rr_graph_sink_t *sink = g_new0(rr_graph_sink_t, 1);
      sink->rate = node->sample_rate_hz;
      sink->channels = node->channels;
      sink->frames = sink->rate / 50u;
      sink->lane_count = count;
      sink->fd = -1;
      g_mutex_init(&sink->lock);
      sink->lanes = g_new0(rr_graph_sink_lane_t, count);
      unsigned edge_index = 0;
      for (unsigned e = 0; e < document->sink_edge_count; e++) {
         const rr_audio_route_sink_edge_t *connection = &document->sink_edges[e];
         if (connection->sink_index != i) {
            continue;
         }
         rr_graph_sink_lane_t *lane = &sink->lanes[edge_index++];
         g_strlcpy(lane->rig_uuid, connection->rig_uuid, sizeof(lane->rig_uuid));
         lane->source_channel = connection->source_channel;
         lane->sink_channel = connection->sink_channel;
         lane->gain_percent = connection->gain_percent;
         lane->samples = g_new0(int16_t, sink->frames);
      }
      char *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, node->name, -1);
      g_snprintf(sink->worker, sizeof(sink->worker), "sink.graph.%.16s", digest ? digest : "unknown");
      g_free(digest);
      const char *device = NULL;
      const bool alsa = !strcmp(rr_audio_device_uri_backend(node->name, &device), "alsa");
      if (!device || !*device || !strcmp(device, "default")) {
         device = NULL;
      }
      const rr_audio_host_pcm_format_t format = {.sample_rate = sink->rate, .channels = sink->channels};
      char dsp_name[32];
      g_snprintf(dsp_name, sizeof(dsp_name), "rrserver-card%u", i);
      const char *provider = alsa ? "alsa" : "pulse";
      sink->native = rr_audio_host_endpoint_new_named(provider, device, RR_AUDIO_HOST_PLAYBACK, &format, dsp_name);
      if (!sink->native) {
         Log(LOG_WARN, "audio.device",
             "Graph playback %s: failed opening %s device '%s' at %u Hz / %u channels",
             node->name, provider, device ? device : "default", sink->rate, sink->channels);
         graph_sink_stop(sink);
         ok = false;
         break;
      }
      Log(LOG_INFO, "audio.device", "Graph playback %s: %s worker created for '%s' at %u Hz / %u channels; physical open pending",
          node->name, provider, device ? device : "default", sink->rate, sink->channels);
      sink->thread = g_thread_new("rr-physical-pcm", graph_sink_clock, sink);
      g_ptr_array_add(fresh, sink);
   }
   g_free(document);
   if (ok) {
      g_mutex_lock(&graph_sinks_lock);
      graph_sinks = fresh;
      g_mutex_unlock(&graph_sinks_lock);
   } else {
      for (guint i = 0; i < fresh->len; i++) {
         graph_sink_stop(g_ptr_array_index(fresh, i));
      }
      g_ptr_array_unref(fresh);
   }
   return ok;
}

/* Revisions and rig detach cannot free a worker while a callback submits. */
static void graph_sinks_submit(const char *uuid, unsigned rate, const int16_t *stereo, size_t frames) {
   if (!uuid || !stereo || !frames) {
      return;
   }
   g_mutex_lock(&graph_sinks_lock);
   for (guint i = 0; graph_sinks && i < graph_sinks->len; i++) {
      rr_graph_sink_t *sink = g_ptr_array_index(graph_sinks, i);
      if (sink->rate != rate || sink->frames != frames) {
         continue;
      }
      g_mutex_lock(&sink->lock);
      for (unsigned n = 0; n < sink->lane_count; n++) {
         rr_graph_sink_lane_t *lane = &sink->lanes[n];
         if (g_ascii_strcasecmp(lane->rig_uuid, uuid)) {
            continue;
         }
         for (size_t f = 0; f < frames; f++) {
            lane->samples[f] = stereo[2 * f + lane->source_channel];
         }
         lane->ready = true;
      }
      g_mutex_unlock(&sink->lock);
   }
   g_mutex_unlock(&graph_sinks_lock);
}

/* An explicit graph capture cable supersedes the old rig-owned device
 * worker. This is essential for exclusive ALSA hw: devices: the one
 * Patchbay card worker must be the only opener for that input. Legacy
 * fwdsp capture remains available for explicitly custom pipelines. */
static bool graph_capture_connected(const char *uuid) {
   if (!uuid || !*uuid || !server_audio_use_engine) {
      return false;
   }
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   bool linked = false;
   if (rrserver_audio_routing_sink_snapshot(doc)) {
      for (unsigned i = 0; i < doc->capture_edge_count; i++) {
         if (!g_ascii_strcasecmp(doc->capture_edges[i].rig_uuid, uuid)) {
            linked = true;
            break;
         }
      }
   }
   g_free(doc);
   return linked;
}
/* A wired physical speaker card supersedes rig-local playback. */
static bool graph_playback_connected(const char *uuid) {
   if (!uuid || !*uuid || !server_audio_use_engine) {
      return false;
   }
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   bool connected = false;
   if (rrserver_audio_routing_sink_snapshot(doc)) {
      for (unsigned i = 0; i < doc->sink_edge_count; i++) {
         if (!g_ascii_strcasecmp(doc->sink_edges[i].rig_uuid, uuid)) {
            connected = true;
            break;
         }
      }
   }
   g_free(doc);
   return connected;
}
/* Tombstones prevent callbacks from recreating a host after rig removal. */
static unsigned server_audio_default_rate = 48000;
static unsigned server_audio_rate(rr_server_rig_t *radio) {
   const char *alias = radio ? rr_rig_registry_alias(rig.rigs, radio) : NULL;
   int rate = alias ? rr_rig_config_get_int(alias, "audio.rate", (int)server_audio_default_rate) : (int)server_audio_default_rate;
   if (rate != 44100 && rate != 48000) {
      Log(LOG_WARN, "routing", "Invalid rig audio.rate=%d; using %u", rate, server_audio_default_rate);
      return server_audio_default_rate;
   }
   return (unsigned)rate;
}

/* The mixer renders stereo for client playback. Server encoders and serial
 * decoders consume mono, so fold identical routed channels at the one and
 * only 16 kHz output bus (no second resampling stage). */
static void server_audio_transport_output(const int16_t *stereo, size_t frames, void *userdata) {
   rr_server_audio_host_t *host = userdata;
   if (!host || !host->radio || !stereo || frames != 320) {
      return;
   }
   int16_t mono[320];
   for (size_t i = 0; i < frames; i++) {
      mono[i] = (int16_t)(((int32_t)stereo[i * 2] + stereo[i * 2 + 1]) / 2);
   }
   /* This is the existing fwdsp subscriber-aware encoder entry point.
    * A source mixed here never keys TX or owns PTT. */
   server_codec_tx_pcm(host->radio, mono, sizeof(mono), false);
}
static void server_audio_aux_output(const int16_t *stereo, size_t frames, void *userdata) {
   rr_server_audio_host_t *host = userdata;
   if (!host || !host->radio || !stereo || frames != 320) {
      return;
   }
   /* The modem is a normal PCM consumer: its final input cable is
    * independently editable, even when the upstream RX/talker mixer runs. */
   if (!rrserver_audio_routing_current_rig(rr_server_rig_id(host->radio)).modem_input_enabled) {
      return;
   }
   int16_t mono[320];
   for (size_t i = 0; i < frames; i++) {
      mono[i] = (int16_t)(((int32_t)stereo[i * 2] + stereo[i * 2 + 1]) / 2);
   }
   rrserver_serial_rx_pcm(host->radio, mono, sizeof(mono));
}
static void server_audio_dispatch(rr_server_rig_t *radio, const void *samples, size_t len) {
   if (!radio || !samples || !len) {
      return;
   }
   rr_audio_route_matrix_t plan;
   if (!rrserver_audio_routing_plan_rig(rr_server_rig_id(radio), &plan)) {
      return;
   }
   if (rr_audio_route_matrix_connected(&plan, RR_AUDIO_ROUTE_SOURCE_CAPTURE, RR_AUDIO_ROUTE_SINK_TRANSPORT)) {
      const void *rx = rrserver_audio_routing_process(samples, len, plan.gain[RR_AUDIO_ROUTE_SINK_TRANSPORT]);
      if (rx) {
         server_codec_tx_pcm(radio, rx, len, false);
      }
   }
   if (rr_audio_route_matrix_connected(&plan, RR_AUDIO_ROUTE_SOURCE_CAPTURE, RR_AUDIO_ROUTE_SINK_AUX_PCM)) {
      const void *serial = rrserver_audio_routing_process(samples, len, plan.gain[RR_AUDIO_ROUTE_SINK_AUX_PCM]);
      if (serial) {
         rrserver_serial_rx_pcm(radio, serial, len);
      }
   }
}
static void server_audio_render(const int16_t *stereo, size_t frames, void *userdata) {
   rr_server_audio_host_t *host = userdata;
   /* The shared mixer has a fixed 20 ms block at 16 kHz. */
   if (!host || !host->radio || !stereo || frames != 320) {
      return;
   }
   rr_audio_route_matrix_t plan;
   if (!rrserver_audio_routing_plan_rig(rr_server_rig_id(host->radio), &plan)) {
      return;
   }
   const bool to_transport = rr_audio_route_matrix_connected(&plan, RR_AUDIO_ROUTE_SOURCE_CAPTURE, RR_AUDIO_ROUTE_SINK_TRANSPORT);
   const bool to_serial = rr_audio_route_matrix_connected(&plan, RR_AUDIO_ROUTE_SOURCE_CAPTURE, RR_AUDIO_ROUTE_SINK_AUX_PCM);
   if (!to_transport && !to_serial) {
      return;
   }
   int16_t remote[320], serial[320];
   for (size_t i = 0; i < frames; i++) {
      remote[i] = stereo[i * 2];
      serial[i] = stereo[i * 2 + 1];
   }
   /* Capture is mixed at 16k once, with independent L/R gains. Codec
    * fan-out stays in fwdsp's existing lazy subscriber-aware workers.
    * The auxiliary PCM consumer has a proper mix input; the virtual
    * modem worker is just one backend adapter for that typed endpoint. */
   if (to_transport && host->transport_mix) {
      rr_audio_engine_push(host->transport_mix, "capture.16", remote, frames);
   }
   if (to_serial && host->aux_mix) {
      rr_audio_engine_push(host->aux_mix, "capture.16", serial, frames);
   }
}
/* Native RX capture runs through the HQ mixer, then enters the narrowband
 * bus once via rr_audio_engine's producer-side FIR. No 16 -> HQ -> 16 loop. */
static void server_audio_rx_hq_output(const int16_t *stereo, size_t frames, void *userdata) {
   rr_server_audio_host_t *host = userdata;
   if (!host || !host->engine || !stereo || frames != host->hq_rate / 50u) {
      return;
   }
   /* Physical capture may be stereo, but both narrowband consumers must
    * receive the same mono RX stream, not one channel each. Downmix at
    * native clock, then the 16k bus performs its single SRC. */
   int16_t mono[960];
   if (frames > G_N_ELEMENTS(mono)) {
      return;
   }
   const gint graph_mask = g_atomic_int_get(&host->graph_capture_mask);
   for (size_t i = 0; i < frames; i++) {
      /* A single wired channel is not inherently 6 dB quieter. When
       * two graph input lanes are wired, average their stereo sum. */
      mono[i] = (int16_t)(graph_mask == 1 ? stereo[2 * i] : graph_mask == 2 ? stereo[2 * i + 1] : ((int32_t)stereo[2 * i] + stereo[2 * i + 1]) / 2);
   }
   rr_audio_engine_push_pcm(host->engine, "rig.rx.hq", mono, frames);
   /* High-rate modem inputs (APRS9600 or multimon-ng) consume genuine
    * hardware-rate samples before the 16k decimator, never invented HQ. */
   const rrserver_audio_route_t modem_route = rrserver_audio_routing_current_rig(rr_server_rig_id(host->radio));
   if (modem_route.capture_to_rx && modem_route.modem_input_enabled) {
      rrserver_serial_rx_pcm_hq(host->radio, mono, frames * sizeof(mono[0]), host->hq_rate);
   }
   /* Native monitor stays entirely on the HQ device clock. Routing it
    * through the 16k bus and back would violate the single-SRC rule. */
   rrserver_audio_route_t route = rrserver_audio_routing_current_rig(rr_server_rig_id(host->radio));
   if (route.capture_to_rx && route.capture_monitor && host->tx_hq) {
      rr_audio_engine_push_pcm(host->tx_hq, "monitor.rx.hq", stereo, frames);
   }
}
/* Only the shared HQ mixer writes the sound card. It produces native-clock
 * stereo PCM, exactly like the client Pulse/PipeWire playback device block. */
static void server_audio_tx_hq_output(const int16_t *stereo, size_t frames, void *userdata) {
   rr_server_audio_host_t *host = userdata;
   if (!host || !stereo || frames != host->hq_rate / 50u) {
      return;
   }
   /* Device output is an explicit audio-graph cable. This gates both the
    * rig-local fwdsp playback fd and graph-owned physical speaker lanes.
    * It does not gate network TX arbitration or change physical PTT. */
   if (!rrserver_audio_routing_current_rig(rr_server_rig_id(host->radio)).playback_to_device) {
      return;
   }
   /* Physical channels are individual graph lanes. Keep the stereo
    * mixer clock and its single low->HQ resampler, then map that native
    * PCM onto the chosen output positions without another SRC. */
   int16_t interleaved[960u * RR_AUDIO_MAX_DEVICE_CHANNELS];
   const void *device_pcm = stereo;
   /* Reconfiguration and the callback share this lock: width and both
    * channel indexes must come from the same staged layout revision. */
   g_mutex_lock(&host->sink_lock);
   size_t channels = host->playback_channels ? host->playback_channels : 2u;
   if (channels != 2 || host->playback_left_channel != 0 || host->playback_right_channel != 1) {
      const rr_audio_channel_edge_t edges[] = {
         {.pcm = stereo, .source_channels = 2, .source_channel = 0, .sink_channel = host->playback_left_channel, .gain_percent = 100},
         {.pcm = stereo, .source_channels = 2, .source_channel = 1, .sink_channel = host->playback_right_channel, .gain_percent = 100}};
      if (!rr_audio_channels_mix_s16(interleaved, frames, (unsigned)channels, edges, G_N_ELEMENTS(edges))) {
         g_mutex_unlock(&host->sink_lock);
         return;
      }
      device_pcm = interleaved;
   }
   if (host->native_tx && !rr_audio_host_endpoint_submit(host->native_tx, device_pcm, frames)) {
      gint64 now = g_get_monotonic_time();
      if (!host->tx_submit_warned_us || now - host->tx_submit_warned_us >= 5000000) {
         host->tx_submit_warned_us = now;
         Log(LOG_WARN, "audio.device", "Rig %s: native TX device refused %zu PCM frames (%u Hz, %zu channels)",
             rr_rig_registry_alias(rig.rigs, host->radio), frames, host->hq_rate, channels);
      }
   } else if (host->sink_fd >= 0 && !host->native_tx &&
              !fwdsp_pcm_write_fd(host->sink_fd, device_pcm, frames * channels * sizeof(int16_t))) {
      Log(LOG_WARN, "audio.device", "Rig %s: legacy TX device write failed; closing PCM endpoint",
          rr_rig_registry_alias(rig.rigs, host->radio));
      close(host->sink_fd);
      host->sink_fd = -1;
   }
   g_mutex_unlock(&host->sink_lock);
   /* Graph-owned physical cards are separate sinks; they receive the
    * native HQ mixer output even if the rig has no legacy speaker fd. */
   graph_sinks_submit(rr_server_rig_id(host->radio), host->hq_rate, stereo, frames);
}
static void server_audio_host_free(rr_server_audio_host_t *host) {
   if (!host) {
      return;
   }
   /* Stop producers first, then the downstream 16 kHz bus. */
   /* Stop producers before downstream sinks: RX HQ -> RX 16k ->
    * serial mixer and TX HQ. Each engine joins its callbacks on free. */
   if (host->rx_hq) {
      rr_audio_engine_free(host->rx_hq);
   }
   if (host->engine) {
      rr_audio_engine_free(host->engine);
   }
   if (host->transport_mix) {
      rr_audio_engine_free(host->transport_mix);
   }
   if (host->aux_mix) {
      rr_audio_engine_free(host->aux_mix);
   }
   if (host->tx_hq) {
      rr_audio_engine_free(host->tx_hq);
   }
   if (host->sink_fd >= 0) {
      close(host->sink_fd);
   }
   rr_audio_host_endpoint_close(host->native_rx);
   rr_audio_host_endpoint_close(host->native_tx);
   g_mutex_clear(&host->sink_lock);
   g_free(host);
}
/* Caller owns server_audio_lock through submission. Detach waits for that
 * lock, then joins the mixer output thread before the rig is freed. */
static rr_server_audio_host_t *server_audio_host_get_locked(rr_server_rig_t *radio) {
   if (!radio || !server_audio_use_engine || g_atomic_int_get(&server_audio_stopping) ||
       (server_audio_detached && g_hash_table_contains(server_audio_detached, radio))) {
      return NULL;
   }
   if (!server_audio_hosts) {
      server_audio_hosts = g_hash_table_new(g_direct_hash, g_direct_equal);
   }
   rr_server_audio_host_t *host = g_hash_table_lookup(server_audio_hosts, radio);
   if (!host) {
      host = g_new0(rr_server_audio_host_t, 1);
      host->radio = radio;
      host->hq_rate = server_audio_rate(radio);
      host->playback_channels = 2;
      host->playback_left_channel = 0;
      host->playback_right_channel = 1;
      host->sink_fd = -1;
      g_mutex_init(&host->sink_lock);
      host->engine = rr_audio_engine_new(server_audio_render, host);
      host->transport_mix = rr_audio_engine_new(server_audio_transport_output, host);
      host->aux_mix = rr_audio_engine_new(server_audio_aux_output, host);
      host->rx_hq = rr_audio_engine_new_rate(host->hq_rate, server_audio_rx_hq_output, host);
      host->tx_hq = rr_audio_engine_new_rate(host->hq_rate, server_audio_tx_hq_output, host);
      const rr_pcm_stream_format_t capture = {.sample_rate_hz = host->hq_rate, .channels = 2, .format = RR_PCM_S16LE};
      const rr_pcm_stream_format_t downmix = {.sample_rate_hz = host->hq_rate, .channels = 1, .format = RR_PCM_S16LE};
      const rr_pcm_stream_format_t narrow = {.sample_rate_hz = 16000, .channels = 1, .format = RR_PCM_S16LE};
      if (!host->engine || !host->transport_mix || !host->aux_mix || !host->rx_hq || !host->tx_hq ||
          !rr_audio_engine_add_stream(host->transport_mix, "capture.16") || !rr_audio_engine_add_stream(host->engine, "rig.rx") ||
          !rr_audio_engine_add_stream_format(host->engine, "rig.rx.hq", &downmix) || !rr_audio_engine_add_stream(host->aux_mix, "capture.16") ||
          !rr_audio_engine_add_stream(host->aux_mix, "transport.16") || !rr_audio_engine_add_stream_format(host->rx_hq, "soundcard.rx", &capture) ||
          !rr_audio_engine_add_stream_format(host->tx_hq, "rig.tx.16", &narrow) || !rr_audio_engine_add_stream_format(host->tx_hq, "monitor.rx.16", &narrow) ||
          !rr_audio_engine_add_stream_format(host->tx_hq, "monitor.rx.hq", &capture) || !rr_audio_engine_start(host->aux_mix) ||
          !rr_audio_engine_start(host->transport_mix) || !rr_audio_engine_start(host->tx_hq) || !rr_audio_engine_start(host->engine) ||
          !rr_audio_engine_start(host->rx_hq)) {
         server_audio_host_free(host);
         host = NULL;
      } else {
         g_hash_table_insert(server_audio_hosts, radio, host);
      }
   }
   return host;
}

static void server_audio_append_engine_stats(GString *report, const char *name, rr_audio_engine_t *engine) {
   if (!engine) {
      g_string_append_printf(report, " %s=off", name);
      return;
   }
   rr_audio_engine_stats_t stats = {0};
   rr_audio_engine_stats(engine, &stats, true);
   g_string_append_printf(report,
                          " %s{ticks=%llu late=%llu max-late-us=%llu skipped=%llu underrun=%llu "
                          "rebuffer=%llu starve=%llu overflow=%llu pushes=%llu max-queue=%llu}",
                          name, (unsigned long long)stats.blocks, (unsigned long long)stats.late_ticks,
                          (unsigned long long)stats.max_late_us, (unsigned long long)stats.skipped_blocks,
                          (unsigned long long)stats.underrun_blocks, (unsigned long long)stats.rebuffer_blocks,
                          (unsigned long long)stats.starvation_events, (unsigned long long)stats.overflow_samples,
                          (unsigned long long)stats.push_calls, (unsigned long long)stats.max_queued_samples);
}

void rrserver_media_log_audio_health(void) {
   if (!server_audio_use_engine) {
      return;
   }
   GString *report = g_string_new(NULL);
   g_mutex_lock(&server_audio_lock);
   if (server_audio_hosts) {
      GHashTableIter iter;
      gpointer key, value;
      g_hash_table_iter_init(&iter, server_audio_hosts);
      while (g_hash_table_iter_next(&iter, &key, &value)) {
         (void)key;
         rr_server_audio_host_t *host = value;
         if (!host || !host->radio) {
            continue;
         }
         const bool capture_ready = host->native_rx && rr_audio_host_endpoint_ready(host->native_rx);
         const bool playback_ready = host->native_tx && rr_audio_host_endpoint_ready(host->native_tx);
         const gint capture_mask = g_atomic_int_get(&host->graph_capture_mask);
         /* Graph sound cards own their physical worker separately from the
          * per-rig mixer host. Do not misreport a valid graph wire as an
          * absent device merely because host->native_rx/native_tx is NULL. */
         const char *capture_state = capture_mask ? "graph-wired" :
                                     !host->native_rx ? "not-configured" :
                                     capture_ready ? "ready" : "not-ready";
         const char *playback_state = host->graph_playback ? "graph-wired" :
                                      !host->native_tx ? "not-configured" :
                                      playback_ready ? "ready" : "not-ready";
         const char *rig_id = rr_server_rig_id(host->radio);
         const char *rig_name = rr_server_rig_name(host->radio);
         if (report->len) {
            g_string_append(report, " | ");
         }
         g_string_append_printf(report,
                                "rig=%s(%s) hq=%uHz channels=%u capture=%s mask=%d device=%s "
                                "playback=%s device=%s",
                                rig_id ? rig_id : "unknown", rig_name ? rig_name : "unnamed", host->hq_rate,
                                host->playback_channels, capture_state, capture_mask,
                                *host->capture_device ? host->capture_device : "(unset)",
                                playback_state, *host->playback_device ? host->playback_device : "(unset)");
         server_audio_append_engine_stats(report, "rx16", host->engine);
         server_audio_append_engine_stats(report, "transport16", host->transport_mix);
         server_audio_append_engine_stats(report, "aux16", host->aux_mix);
         server_audio_append_engine_stats(report, "rxHQ", host->rx_hq);
         server_audio_append_engine_stats(report, "txHQ", host->tx_hq);
      }
   }
   g_mutex_unlock(&server_audio_lock);
   for (guint i = 0; graph_captures && i < graph_captures->len; i++) {
      rr_graph_capture_t *capture = g_ptr_array_index(graph_captures, i);
      const bool ready = capture->native && rr_audio_host_endpoint_ready(capture->native);
      if (report->len) {
         g_string_append(report, " | ");
      }
      g_string_append_printf(report,
                             "capture-card=%s{ready=%s rate=%u channels=%u lanes=%u pcm-buffers=%llu "
                             "nonzero-buffers=%llu frames=%llu nonzero-frames=%llu mixer-admitted-frames=%llu "
                             "mixer-rejected-frames=%llu}",
                             capture->name, ready ? "yes" : "no", capture->rate, capture->channels, capture->lanes->len,
                             (unsigned long long)capture->pcm_buffers, (unsigned long long)capture->nonzero_buffers,
                             (unsigned long long)capture->pcm_frames, (unsigned long long)capture->nonzero_frames,
                             (unsigned long long)capture->mixer_admitted_frames, (unsigned long long)capture->mixer_rejected_frames);
      capture->pcm_buffers = capture->nonzero_buffers = capture->pcm_frames = capture->nonzero_frames = 0;
      capture->mixer_admitted_frames = capture->mixer_rejected_frames = 0;
   }
   if (report->len) {
      Log(LOG_INFO, "audio.graph", "Server audio health/5m %s", report->str);
   }
   g_string_free(report, TRUE);
}

/* Physical capture is copied from RustyAxe's bounded worker queue onto
 * this core tick. Holding the host lock also guards rig hot-removal. */
static void server_native_host_pcm(const int16_t *pcm, size_t frames, void *userdata) {
   rr_server_audio_host_t *host = userdata;
   if (!host || !host->radio || !host->rx_hq || !pcm || !frames || !rrserver_audio_routing_current_rig(rr_server_rig_id(host->radio)).capture_to_rx) {
      return;
   }
   server_audio_sync_rx_gains(host);
   rr_audio_engine_push_pcm(host->rx_hq, "soundcard.rx", pcm, frames);
}
static void server_audio_native_hosts_poll(void) {
   g_mutex_lock(&server_audio_lock);
   if (server_audio_hosts && !g_atomic_int_get(&server_audio_stopping)) {
      GHashTableIter iter;
      gpointer value;
      g_hash_table_iter_init(&iter, server_audio_hosts);
      while (g_hash_table_iter_next(&iter, NULL, &value)) {
         rr_server_audio_host_t *host = value;
         if (host->native_rx) {
            rr_audio_host_endpoint_drain(host->native_rx, server_native_host_pcm, host, 8);
         }
      }
   }
   g_mutex_unlock(&server_audio_lock);
}
/* Worker fd5 is an ordinary graph PCM producer. It may feed the
 * subscribed network transport only when an administrator connected that
 * audio edge. It NEVER goes to the rig's TX soundcard or activates PTT.
 * Modem streams enter their own source slots in the same 16k mixer as
 * capture, rather than interleaving independent writes to fwdsp. */
static void server_audio_modem_source(const char *name, const char *rig_alias, const void *pcm, size_t bytes, void *userdata) {
   (void)userdata;
   if (!name || !*name || !rig_alias || !*rig_alias || !pcm || !bytes || (bytes & 1u) || !rig.rigs || g_atomic_int_get(&server_audio_stopping)) {
      return;
   }
   rr_server_rig_t *radio = rr_rig_registry_find_alias(rig.rigs, rig_alias);
   if (!radio) {
      return;
   }
   rr_audio_route_matrix_t plan;
   if (!rrserver_audio_routing_plan_modem(rr_server_rig_id(radio), name, &plan)) {
      return;
   }
   const bool to_network = rr_audio_route_matrix_connected(&plan, RR_AUDIO_ROUTE_SOURCE_AUX_PCM, RR_AUDIO_ROUTE_SINK_TRANSPORT);
   const bool to_playback = rr_audio_route_matrix_connected(&plan, RR_AUDIO_ROUTE_SOURCE_AUX_PCM, RR_AUDIO_ROUTE_SINK_PLAYBACK);
   if (!to_network && !to_playback) {
      return;
   }
   /* A talker's active rig must never be fed back through an auxiliary
    * decoder. This routing does not assert or acquire physical PTT. */
   if (whos_talking() && rig.ptt_rig == radio) {
      return;
   }
   bool native_sink = false, legacy_sink = false;
   g_mutex_lock(&server_audio_lock);
   rr_server_audio_host_t *host = server_audio_host_get_locked(radio);
   if (host) {
      char source[96];
      g_snprintf(source, sizeof(source), "modem.%s", name);
      if (to_network && host->transport_mix && rr_audio_engine_add_stream(host->transport_mix, source)) {
         rr_audio_engine_push(host->transport_mix, source, pcm, bytes / sizeof(int16_t));
      }
      native_sink = to_playback && host->tx_native;
      legacy_sink = to_playback && !host->tx_native && !strcmp(host->playback_device, "legacy");
      /* Normal 16k PCM producer -> HQ playback engine. Its existing
       * per-producer FIR converts once and its HQ device is the only sink.
       * Never write unconverted 16k samples to a native-rate fwdsp input. */
      if (native_sink && host->tx_hq &&
          rr_audio_engine_add_stream_format(host->tx_hq, source, &(rr_pcm_stream_format_t){.sample_rate_hz = 16000, .channels = 1, .format = RR_PCM_S16LE})) {
         rr_audio_engine_push(host->tx_hq, source, pcm, bytes / sizeof(int16_t));
      }
   }
   g_mutex_unlock(&server_audio_lock);
   /* Legacy playback workers accept the same 16k mono PCM as talkback.
    * Route to the existing fwdsp sink instead of mixing into an unattached
    * HQ engine. The endpoint never asserts PTT. */
   if (legacy_sink) {
      char endpoint[128];
      const char *sink = rig_endpoint(radio, true, endpoint, sizeof(endpoint));
      if (sink) {
         fwdsp_processor_write(sink, pcm, bytes);
      }
   }
}
/* RX-only worker adapters use the same source graph as modem PCM.
 * This neither owns a transmitter nor attempts a CAT/PTT operation. */
void rrserver_media_audio_source_16k(const char *name, const char *rig_alias, const void *pcm, size_t bytes) {
   server_audio_modem_source(name, rig_alias, pcm, bytes, NULL);
}
/* Native-rate script producer. No script can invent a route: it must have
 * an explicit per-rig, non-inherited, administrator-saved cable. Each actual
 * mixer owns its producer-side SRC, so high-rate files are not first forced
 * through 16 kHz if the selected destination is HQ playback. */
void rrserver_media_audio_script_source(const char *id, const char *rig_alias, const int16_t *pcm, size_t frames, unsigned rate) {
   if (!id || !g_str_has_prefix(id, "rrs.") || !rig_alias || !*rig_alias || !pcm || !frames || frames > 960 ||
       (rate != 16000 && rate != 44100 && rate != 48000) || frames != rate / 50 || !rig.rigs || g_atomic_int_get(&server_audio_stopping)) {
      return;
   }
   rr_server_rig_t *radio = rr_rig_registry_find_alias(rig.rigs, rig_alias);
   if (!radio) {
      return;
   }
   bool network = false, playback = false;
   rrserver_audio_routing_script_status(rr_server_rig_id(radio), id, &network, &playback);
   if (!network && !playback) {
      return;
   }
   /* Do not loop script audio back into a rig currently hosting a talker.
    * PTT authorization is independent of every PCM cable. */
   if (whos_talking() && rig.ptt_rig == radio) {
      return;
   }
   const rr_pcm_stream_format_t format = {rate, 1, RR_PCM_S16LE};
   bool legacy_sink = false;
   g_mutex_lock(&server_audio_lock);
   rr_server_audio_host_t *host = server_audio_host_get_locked(radio);
   if (host) {
      if (network && host->transport_mix && rr_audio_engine_add_stream_format(host->transport_mix, id, &format)) {
         rr_audio_engine_push_pcm(host->transport_mix, id, pcm, frames);
      }
      if (playback && host->tx_hq && host->tx_native && rr_audio_engine_add_stream_format(host->tx_hq, id, &format)) {
         rr_audio_engine_push_pcm(host->tx_hq, id, pcm, frames);
      }
      legacy_sink = playback && !host->tx_native && rate == 16000 && !strcmp(host->playback_device, "legacy");
   }
   g_mutex_unlock(&server_audio_lock);
   if (legacy_sink) {
      char endpoint[128];
      const char *sink = rig_endpoint(radio, true, endpoint, sizeof(endpoint));
      if (sink) {
         fwdsp_processor_write(sink, pcm, frames * sizeof(int16_t));
      }
   }
}
/* Keep the branch gains coherent for both native HQ capture and the
 * legacy 16 kHz RX callback. Both sources converge on the 16 kHz mixer. */
static void server_audio_sync_rx_gains(rr_server_audio_host_t *host) {
   if (!host || !host->engine) {
      return;
   }
   const rrserver_audio_route_t route = rrserver_audio_routing_current_rig(rr_server_rig_id(host->radio));
   rr_audio_engine_gains(host->engine, route.remote_gain_percent, route.serial_gain_percent);
}
/* A native-rate stereo callback from the same Pulse/PipeWire device
 * recipe used by rrclient; 16 kHz codec/bridge RX bypasses this HQ leg. */
static void rrserver_rig_rx_hq_pcm(const char *name, const void *pcm, size_t bytes, void *userdata) {
   (void)name;
   rr_server_rig_t *radio = userdata;
   if (!pcm || !bytes || !radio || (bytes & 3u) || g_atomic_int_get(&server_audio_stopping)) {
      return;
   }
   g_mutex_lock(&server_audio_lock);
   if (g_atomic_int_get(&server_audio_stopping) || (server_audio_detached && g_hash_table_contains(server_audio_detached, radio)) ||
       !rrserver_audio_routing_current_rig(rr_server_rig_id(radio)).capture_to_rx) {
      g_mutex_unlock(&server_audio_lock);
      return;
   }
   rr_server_audio_host_t *host = server_audio_host_get_locked(radio);
   if (host) {
      server_audio_sync_rx_gains(host);
      rr_audio_engine_push_pcm(host->rx_hq, "soundcard.rx", pcm, bytes / 4u);
   }
   g_mutex_unlock(&server_audio_lock);
}
void rrserver_media_rx_pcm(rr_server_rig_t *radio, const void *samples, size_t len) {
   if (!radio || !samples || !len || g_atomic_int_get(&server_audio_stopping)) {
      return;
   }
   /* The upstream fwdsp contract is 16 kHz mono S16. Reject incomplete
    * sample frames rather than leaking a truncated buffer into the engine. */
   if (len & 1u) {
      return;
   }
   g_mutex_lock(&server_audio_lock);
   if (g_atomic_int_get(&server_audio_stopping) || (server_audio_detached && g_hash_table_contains(server_audio_detached, radio))) {
      g_mutex_unlock(&server_audio_lock);
      return;
   }
   rrserver_audio_route_t route = rrserver_audio_routing_current_rig(rr_server_rig_id(radio));
   if (!route.capture_to_rx) {
      g_mutex_unlock(&server_audio_lock);
      return;
   }
   rr_server_audio_host_t *host = server_audio_host_get_locked(radio);
   if (host) {
      /* Legacy/bridge 16k PCM enters the same graph as native capture.
       * It may feed an independent HQ playback monitor with one SRC. */
      server_audio_sync_rx_gains(host);
      if (route.capture_monitor && host->tx_hq) {
         rr_audio_engine_push(host->tx_hq, "monitor.rx.16", samples, len / sizeof(int16_t));
      }
   }
   bool mixer_present = host != NULL;
   bool queued = mixer_present && rr_audio_engine_push(host->engine, "rig.rx", samples, len / 2);
   g_mutex_unlock(&server_audio_lock);
   if (mixer_present) {
      /* Once a rig has a mixer, do not bypass its buffer and gain stages
       * merely because a single producer push failed. Keep one PCM path
       * and preserve the existing ordered 20 ms output clock. */
      (void)queued;
      return;
   }
   /* Compatibility for mixer construction failure or explicitly disabled
    * engine mode: still apply the shared graph's RX branch policy. */
   server_audio_dispatch(radio, samples, len);
}
void rrserver_media_audio_attach_rig(rr_server_rig_t *radio) {
   if (!radio) {
      return;
   }
   g_mutex_lock(&server_audio_lock);
   if (server_audio_detached) {
      g_hash_table_remove(server_audio_detached, radio);
   }
   g_mutex_unlock(&server_audio_lock);
}
void rrserver_media_audio_detach_rig(rr_server_rig_t *radio) {
   if (!radio) {
      return;
   }
   g_mutex_lock(&server_audio_lock);
   if (!g_atomic_int_get(&server_audio_stopping)) {
      if (!server_audio_detached) {
         server_audio_detached = g_hash_table_new(g_direct_hash, g_direct_equal);
      }
      g_hash_table_add(server_audio_detached, radio);
   }
   rr_server_audio_host_t *host = server_audio_hosts ? g_hash_table_lookup(server_audio_hosts, radio) : NULL;
   if (host) {
      g_hash_table_steal(server_audio_hosts, radio);
   }
   g_mutex_unlock(&server_audio_lock);
   if (host) {
      /* Joins the worker thread, so no output callback can touch the
       * radio after this function returns. Never join under global lock. */
      server_audio_host_free(host);
   }
}
void rrserver_media_audio_shutdown(void) {
   if (server_script_sources) {
      g_hash_table_remove_all(server_script_sources);
   }
   rrserver_serial_modem_pcm_set_output(NULL, NULL);
   shared_rx_stop();
   graph_capture_stop();
   graph_sinks_stop();
   server_virtual_devices_shutdown();
   g_atomic_int_set(&server_audio_stopping, 1);
   g_mutex_lock(&server_audio_lock);
   GHashTable *hosts = server_audio_hosts;
   GHashTable *detached = server_audio_detached;
   server_audio_hosts = NULL;
   server_audio_detached = NULL;
   g_mutex_unlock(&server_audio_lock);
   if (hosts) {
      GHashTableIter iter;
      gpointer value;
      g_hash_table_iter_init(&iter, hosts);
      while (g_hash_table_iter_next(&iter, NULL, &value)) {
         rr_server_audio_host_t *host = value;
         server_audio_host_free(host);
      }
      g_hash_table_destroy(hosts);
   }
   if (detached) {
      g_hash_table_destroy(detached);
   }
}

/* Runtime adapter for rx.codec: fwdsp decoder PCM enters the server
 * patchbay only after the existing PTT/talker arbitration has accepted it.
 * The downstream TX mixer or legacy sink is unchanged. */
static void server_codec_rx_pcm(rr_server_rig_t *radio, struct rr_mediachan *channel, const void *samples, size_t len) {
   if (!radio || !channel || !samples || !len || (len & 1u) || !media_rx_has_talker(radio, channel)) {
      return;
   }
   char id[128];
   rr_audio_route_port_descriptor_t port;
   if (!rr_audio_route_transport_id(rr_server_rig_id(radio), id, sizeof(id)) || !rr_audio_route_transport_port_at(id, true, &port) || !port.output ||
       port.rate_hz != 16000) {
      return;
   }
   char endpoint[128];
   /* Talker eligibility was verified before entering the transport
    * decoder's PCM output. The graph decides destinations, not PTT rights.
    * Codec processes are still started lazily by media_feed_rx. */
   rr_audio_route_matrix_t plan;
   if (!rrserver_audio_routing_plan_rig(rr_server_rig_id(radio), &plan)) {
      return;
   }
   const bool play = rr_audio_route_matrix_connected(&plan, RR_AUDIO_ROUTE_SOURCE_TRANSPORT, RR_AUDIO_ROUTE_SINK_PLAYBACK);
   const bool serial = rr_audio_route_matrix_connected(&plan, RR_AUDIO_ROUTE_SOURCE_TRANSPORT, RR_AUDIO_ROUTE_SINK_AUX_PCM);
   const bool codec = rr_audio_route_matrix_connected(&plan, RR_AUDIO_ROUTE_SOURCE_TRANSPORT, RR_AUDIO_ROUTE_SINK_TRANSPORT);
   const char *sink = play ? rig_endpoint(radio, true, endpoint, sizeof(endpoint)) : NULL;
   size_t slot = channel - media_channels;
   const time_t now = time(NULL);
   if (!rig_tx_pcm_seen[slot] || now < rig_tx_pcm_seen[slot] || now - rig_tx_pcm_seen[slot] >= 300) {
      rig_tx_pcm_seen[slot] = now;
      Log(LOG_INFO, "pcm.hub", "Rig %s: active authenticated talker PCM (5m summary; %zu samples, playback=%s, serial=%s, codec=%s)",
          rr_rig_registry_alias(rig.rigs, radio), len / sizeof(int16_t),
          play ? "wired" : "disconnected", serial ? "wired" : "disconnected",
          codec ? "wired" : "disconnected");
   }
   bool sent = false;
   bool native = false;
   bool graph_output = false;
   if (play && server_audio_use_engine) {
      g_mutex_lock(&server_audio_lock);
      rr_server_audio_host_t *host = server_audio_host_get_locked(radio);
      if (host && host->tx_native) {
         native = true;
         graph_output = host->graph_playback;
         bool ready = graph_output;
         if (!graph_output) {
            g_mutex_lock(&host->sink_lock);
            if (host->sink_fd < 0 && !host->native_tx) {
               host->sink_fd = fwdsp_processor_dup_input(host->tx_endpoint);
            }
            ready = host->native_tx != NULL || host->sink_fd >= 0;
            g_mutex_unlock(&host->sink_lock);
         }
         if (ready) {
            sent = rr_audio_engine_push(host->tx_hq, "rig.tx.16", samples, len / sizeof(int16_t));
         }
      }
      g_mutex_unlock(&server_audio_lock);
   }
   if ((sink || graph_output) && !(native ? sent : fwdsp_processor_write(sink, samples, len)) &&
       (rig_tx_write_warned[slot] == 0 || now < rig_tx_write_warned[slot] || now - rig_tx_write_warned[slot] >= 5)) {
      rig_tx_write_warned[slot] = now;
      char description[512];
      Log(LOG_WARN, "pcm.hub", "Unable to feed decoded talker PCM to %s (%s)", graph_output ? "graph playback" : sink,
          media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));
   }
   if (serial) {
      const void *source = rrserver_audio_routing_process(samples, len, plan.gain[RR_AUDIO_ROUTE_SINK_AUX_PCM]);
      bool mixed = false;
      if (source && server_audio_use_engine) {
         g_mutex_lock(&server_audio_lock);
         rr_server_audio_host_t *host = server_audio_host_get_locked(radio);
         if (host && host->aux_mix) {
            mixed = rr_audio_engine_push(host->aux_mix, "transport.16", source, len / sizeof(int16_t));
         }
         g_mutex_unlock(&server_audio_lock);
      }
      if (source && !mixed) {
         rrserver_serial_rx_pcm(radio, source, len);
      }
   }
   /* A single transport block exposes the same encoder/decoder workers.
    * The existing subscribed/recorded channel fan-out is authoritative. */
   if (codec) {
      server_codec_tx_pcm(radio, samples, len, true);
   }
}

static void rrserver_talker_pcm(const char *channel_uuid, const void *samples, size_t len, void *user_data) {
   (void)user_data;
   struct rr_mediachan *channel = media_chan_find_uuid(channel_uuid);
   rr_server_rig_t *radio = channel ? rr_rig_registry_find_uuid(rig.rigs, channel->rig_uuid) : NULL;
   server_codec_rx_pcm(radio, channel, samples, len);
}

static bool start_rig_audio(rr_server_rig_t *radio, void *user) {
   (void)user;
   const char *rig_alias = radio && rig.rigs ? rr_rig_registry_alias(rig.rigs, radio) : NULL;
   if (rig_alias && !rr_rig_config_get_bool(rig_alias, "enabled", true)) {
      rrserver_media_audio_detach_rig(radio);
      Log(LOG_INFO, "audio.device", "Rig %s enabled=false: skipping PCM device startup", rig_alias);
      return false;
   }

   // Bridge capture arrives over its dedicated media socket, not a sound card.
   if (!radio || !rr_server_rig_backend(radio) || !strcmp(rr_server_rig_backend(radio)->type->name, "bridge")) {
      return false;
   }
   char rx_buf[128], tx_buf[128];
   const char *rx = rig_endpoint(radio, false, rx_buf, sizeof(rx_buf));
   const char *tx = rig_endpoint(radio, true, tx_buf, sizeof(tx_buf));
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   const char *mode = rr_rig_config_get(alias, "audio.pipeline-mode");
   if (!mode) {
      mode = cfg_get("audio.pipeline-mode");
   }
   const bool requested_generated = mode && !g_ascii_strcasecmp(mode, "generated");
   /* A named synthetic source is not a sound card. In particular, a
    * generated device worker for src.pink would attempt to open
    * processor-mic (pulsesrc), which fails on headless rrserver hosts. */
   const bool synthetic_rx = rx && (!strcmp(rx, "src.pink") || !strcmp(rx, "src.tone") || !strcmp(rx, "src.tone660"));

   const char *backend_name = rr_rig_config_get(alias, "audio.device-backend");
   if (!backend_name || !*backend_name) {
      backend_name = cfg_get("audio.device-backend");
   }
   const bool alsa_backend = backend_name && !g_ascii_strcasecmp(backend_name, "alsa");
   if (backend_name && *backend_name && !alsa_backend && g_ascii_strcasecmp(backend_name, "pulse")) {
      Log(LOG_WARN, "audio.device", "Rig %s: unknown audio backend '%s'", alias, backend_name);
      return true;
   }

   char override_source[256], override_sink[256];
   const bool device_override = rrserver_audio_routing_device_for_rig(rr_server_rig_id(radio), true, override_source, sizeof(override_source)) ||
                                rrserver_audio_routing_device_for_rig(rr_server_rig_id(radio), false, override_sink, sizeof(override_sink));
   /* Explicitly choosing a Pulse device in the patchbay opts that rig
    * into generated workers even when its legacy mode was configured. */
   unsigned saved_channels = 0, saved_left = 0, saved_right = 1;
   const bool layout_override = rrserver_audio_routing_playback_layout(rr_server_rig_id(radio), &saved_channels, &saved_left, &saved_right);
   const bool graph_playback = graph_playback_connected(rr_server_rig_id(radio));
   const bool generated = (requested_generated || alsa_backend || device_override || layout_override || graph_playback ||
                           graph_capture_connected(rr_server_rig_id(radio)) || rrserver_audio_routing_capture_channel(rr_server_rig_id(radio)) >= 0) &&
                          server_audio_use_engine;
   if (requested_generated && !server_audio_use_engine) {
      Log(LOG_WARN, "routing",
          "Rig %s: generated HQ Pulse/PipeWire pipeline "
          "requires audio.routing.use-engine=true; using legacy endpoints",
          alias);
   }
   const unsigned rate = server_audio_rate(radio);
   char captured_device[256], played_device[256];
   const char *capture_device = rrserver_audio_routing_device_for_rig(rr_server_rig_id(radio), true, captured_device, sizeof(captured_device))
                                   ? captured_device
                                   : rr_rig_config_get(alias, "audio.capture-device");
   const char *playback_device = rrserver_audio_routing_device_for_rig(rr_server_rig_id(radio), false, played_device, sizeof(played_device))
                                    ? played_device
                                    : rr_rig_config_get(alias, "audio.playback-device");
   /* A rig may select discrete physical speakers in a shared surround
    * sink. Different rigs can therefore feed different channels of the
    * SAME Pulse device without mixing their program material in software.
    * Indices follow GStreamer canonical positions and are zero-based.
    * Invalid settings must fail closed rather than writing mismatched PCM
    * into a stereo fwdsp worker. */
   const int requested_channels = layout_override ? (int)saved_channels : rr_rig_config_get_int(alias, "audio.playback-channels", 2);
   const int requested_left = layout_override ? (int)saved_left : rr_rig_config_get_int(alias, "audio.playback-left-channel", 0);
   const int requested_right = layout_override ? (int)saved_right : rr_rig_config_get_int(alias, "audio.playback-right-channel", 1);
   const bool layout_valid = (requested_channels == 2 || requested_channels == 4 || requested_channels == 6 || requested_channels == 8) &&
                             requested_left >= 0 && requested_right >= 0 && requested_left < requested_channels && requested_right < requested_channels;
   if (!layout_valid) {
      Log(LOG_WARN, "audio.device", "Rig %s: invalid playback channel layout %d (L=%d R=%d)", alias, requested_channels, requested_left, requested_right);
      return true;
   }
   const bool surround = requested_channels > 2;
   if (surround && !generated) {
      Log(LOG_WARN, "audio.device", "Rig %s: multichannel playback requires generated fwdsp pipeline", alias);
      return true;
   }
   /* Synthetic sources are 16 kHz mono already. Never inject a Pulse/ALSA
    * capture recipe or send their PCM to the HQ callback. This is
    * independent of generated playback and the server audio engine. */
   const bool graph_capture = generated && graph_capture_connected(rr_server_rig_id(radio));
   const bool custom_pipeline = mode && !g_ascii_strcasecmp(mode, "configured");
   /* Generated hardware is graph-owned; only sound-card blocks call
    * rr_audio_host_endpoint_new(). A rig is a PCM consumer/producer, never
    * the proprietor of an ALSA or PipeWire device. */
   const int capture_side = -1;
   if (synthetic_rx && generated) {
      Log(LOG_INFO, "audio.device", "Rig %s: synthetic endpoint %s uses its own 16 kHz pipeline (no sound server required)", alias, rx);
   }
   bool source_ok = !rx || graph_capture ||
                    (synthetic_rx                    ? fwdsp_audio_capture_start(rx, NULL, rrserver_rig_rx_pcm, radio)
                     : custom_pipeline || !generated ? fwdsp_audio_capture_start(rx, NULL, rrserver_rig_rx_pcm, radio)
                                                     : true);
   bool sink_ok = !tx || graph_playback || (custom_pipeline || !generated ? fwdsp_audio_playback_start(tx, NULL) : true);
   if (graph_playback && sink_ok && generated && server_audio_use_engine) {
      g_mutex_lock(&server_audio_lock);
      rr_server_audio_host_t *host = server_audio_host_get_locked(radio);
      if (host) {
         host->tx_native = true;
         host->graph_playback = graph_playback;
         g_mutex_lock(&host->sink_lock);
         host->playback_channels = (unsigned)requested_channels;
         host->playback_left_channel = (unsigned)requested_left;
         host->playback_right_channel = (unsigned)requested_right;
         g_mutex_unlock(&host->sink_lock);
         g_strlcpy(host->tx_endpoint, (tx && !graph_playback) ? tx : "", sizeof(host->tx_endpoint));
         /* A graph card owns the physical clock and external fwdsp worker. */
         rr_audio_engine_set_idle_output(host->tx_hq, !graph_playback);
         if (!graph_playback && !host->native_tx) {
            g_mutex_lock(&host->sink_lock);
            host->sink_fd = fwdsp_processor_dup_input(tx);
            g_mutex_unlock(&host->sink_lock);
         }
      }
      g_mutex_unlock(&server_audio_lock);
   }
   /* Keep actual selections with the host so a later graph edit only
    * restarts the one physical rig whose Pulse/PipeWire endpoint changed. */
   if ((rx || tx || graph_playback) && source_ok && sink_ok && server_audio_use_engine) {
      g_mutex_lock(&server_audio_lock);
      rr_server_audio_host_t *host = server_audio_host_get_locked(radio);
      if (host) {
         g_strlcpy(host->rx_endpoint, (rx && (custom_pipeline || synthetic_rx)) ? rx : "", sizeof(host->rx_endpoint));
         g_strlcpy(host->tx_endpoint, (tx && custom_pipeline && !graph_playback) ? tx : "", sizeof(host->tx_endpoint));
         host->capture_side = capture_side;
         g_strlcpy(host->capture_device, generated ? (capture_device && *capture_device ? capture_device : "default") : "legacy", sizeof(host->capture_device));
         g_strlcpy(host->playback_device, generated ? (playback_device && *playback_device ? playback_device : "default") : "legacy",
                   sizeof(host->playback_device));
      }
      g_mutex_unlock(&server_audio_lock);
   }

   Log(source_ok && sink_ok ? LOG_INFO : LOG_WARN, "audio.device",
       "Rig %s PCM endpoints: RX=%s (%s), TX=%s (%s)", alias,
       graph_capture ? "SrvRouting" : rx ? rx : "none",
       graph_capture ? "graph-wired" : !rx ? "unwired" : source_ok ? "ready" : "unavailable",
       graph_playback ? "SrvRouting" : tx ? tx : "none",
       graph_playback ? "graph-wired" : !tx ? "unwired" : sink_ok ? "ready" : "unavailable");

   return !source_ok || !sink_ok;
}

/* Hot-added rigs need the same PCM initialization as startup.
 * Unlike a global device reload, this never interrupts other rigs. */
bool rrserver_media_audio_start_rig(rr_server_rig_t *radio) {
   if (!radio || !rig.rigs || g_atomic_int_get(&server_audio_stopping) || whos_talking())
      return false;
   rrserver_media_audio_attach_rig(radio);
   bool ok = !start_rig_audio(radio, NULL);
   /* Shared cards retain lane definitions while a rig is disabled. */
   if (ok && rr_server_rig_backend(radio)) {
      g_mutex_lock(&server_audio_lock);
      for (guint i=0; graph_captures && i<graph_captures->len; i++) {
         rr_graph_capture_t *card=g_ptr_array_index(graph_captures,i);
         for (guint j=0; j<card->lanes->len; j++) {
            rr_graph_capture_lane_t *edge=g_ptr_array_index(card->lanes,j);
            if (g_ascii_strcasecmp(edge->rig_uuid,rr_server_rig_id(radio))) continue;
            rr_server_audio_host_t *host=server_audio_host_get_locked(radio);
            const rr_pcm_stream_format_t fmt={.sample_rate_hz=card->rate,.channels=1,.format=RR_PCM_S16LE};
            if (!host || !host->rx_hq || !rr_audio_engine_add_stream_format(host->rx_hq,edge->stream_id,&fmt) ||
                !rr_audio_engine_route(host->rx_hq,edge->stream_id,edge->target_channel?'R':'L')) { ok=false; continue; }
            g_atomic_int_or(&host->graph_capture_mask,(gint)(1u<<edge->target_channel));
         }
      }
      g_mutex_unlock(&server_audio_lock);
   }
   Log(ok ? LOG_INFO : LOG_WARN, "audio.device",
       "Hot-added rig %s PCM startup %s", rr_rig_registry_alias(rig.rigs, radio),
       ok ? "completed" : "failed");
   return ok;
}

/* Device changes are infrequent and explicitly confirmed. Stop the
 * old fwdsp workers before constructing the new recipe; preserve all
 * 16k/HQ mixer graph state and do not touch PTT ownership. */
static bool reload_rig_audio(rr_server_rig_t *radio, void *user) {
   (void)user;
   if (!radio || !rr_server_rig_backend(radio) || !strcmp(rr_server_rig_backend(radio)->type->name, "bridge")) {
      return false;
   }
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   char capture_override[256], playback_override[256];
   const gboolean capture_selected = rrserver_audio_routing_device_for_rig(rr_server_rig_id(radio), true, capture_override, sizeof(capture_override));
   const gboolean playback_selected = rrserver_audio_routing_device_for_rig(rr_server_rig_id(radio), false, playback_override, sizeof(playback_override));
   const char *capture = capture_selected ? capture_override : rr_rig_config_get(alias, "audio.capture-device");
   const char *playback = playback_selected ? playback_override : rr_rig_config_get(alias, "audio.playback-device");
   if (!capture || !*capture) {
      capture = "default";
   }
   if (!playback || !*playback) {
      playback = "default";
   }
   const char *mode = rr_rig_config_get(alias, "audio.pipeline-mode");
   if (!mode) {
      mode = cfg_get("audio.pipeline-mode");
   }
   unsigned saved_width = 0, saved_left = 0, saved_right = 1;
   const gboolean saved_layout = rrserver_audio_routing_playback_layout(rr_server_rig_id(radio), &saved_width, &saved_left, &saved_right);
   const unsigned width = saved_layout ? saved_width : (unsigned)rr_rig_config_get_int(alias, "audio.playback-channels", 2);
   const unsigned left = saved_layout ? saved_left : (unsigned)rr_rig_config_get_int(alias, "audio.playback-left-channel", 0);
   const unsigned right = saved_layout ? saved_right : (unsigned)rr_rig_config_get_int(alias, "audio.playback-right-channel", 1);
   const bool graph_playback = graph_playback_connected(rr_server_rig_id(radio));
   const gboolean generated =
      server_audio_use_engine && ((mode && !g_ascii_strcasecmp(mode, "generated")) || capture_selected || playback_selected || saved_layout || graph_playback ||
                                  rrserver_audio_routing_capture_channel(rr_server_rig_id(radio)) >= 0);
   if (!generated) {
      capture = playback = "legacy";
   }
   const int capture_side = shared_rx_enabled(radio) ? shared_rx_side(radio) : -1;
   const bool capture_graph_override = rrserver_audio_routing_capture_channel(rr_server_rig_id(radio)) >= 0;
   char old_rx[128] = {0}, old_tx[128] = {0};
   rr_audio_host_endpoint_t *old_native_rx = NULL, *old_native_tx = NULL;
   /* Never acquire the routing document mutex while holding the audio
    * host lock: the admin Apply path also uses these locks. */
   g_mutex_lock(&server_audio_lock);
   rr_server_audio_host_t *host = server_audio_hosts ? g_hash_table_lookup(server_audio_hosts, radio) : NULL;
   if (host && host->graph_playback == graph_playback && host->capture_side == capture_side && !strcmp(host->capture_device, capture) &&
       !strcmp(host->playback_device, playback) && host->playback_channels == width && host->playback_left_channel == left &&
       host->playback_right_channel == right) {
      g_mutex_unlock(&server_audio_lock);
      return false;
   }
   /* Legacy rigs without a device override don't need a native pipeline
    * restart just because a different rig was reconfigured. */
   if (!host && !capture_selected && !playback_selected && !saved_layout && !graph_playback && !capture_graph_override) {
      g_mutex_unlock(&server_audio_lock);
      return false;
   }
   if (host) {
      g_strlcpy(old_rx, host->rx_endpoint, sizeof(old_rx));
      g_strlcpy(old_tx, host->tx_endpoint, sizeof(old_tx));
      old_native_rx = host->native_rx;
      host->native_rx = NULL;
      g_mutex_lock(&host->sink_lock);
      old_native_tx = host->native_tx;
      host->native_tx = NULL;
      if (host->sink_fd >= 0) {
         close(host->sink_fd);
      }
      host->sink_fd = -1;
      g_mutex_unlock(&host->sink_lock);
      host->tx_native = false;
      host->graph_playback = false;
      if (host->tx_hq) {
         rr_audio_engine_set_idle_output(host->tx_hq, false);
      }
   }
   g_mutex_unlock(&server_audio_lock);
   rr_audio_host_endpoint_close(old_native_rx);
   rr_audio_host_endpoint_close(old_native_tx);
   /* Stop the *previous* endpoint identity (possibly a configured
    * legacy worker). Selecting a Pulse device now uses a private
    * src.<alias>/sink.<alias> worker, never overwrites shared src.pink. */
   if (*old_rx) {
      fwdsp_processor_stop(old_rx);
   } else if (!shared_rx_enabled(radio)) {
      /* Shared graph capture has no per-rig worker to stop. */
      const char *previous = rr_rig_config_get(alias, "audio.source");
      if (previous && *previous && g_ascii_strcasecmp(previous, "none")) {
         fwdsp_processor_stop(previous);
      }
   }
   if (*old_tx) {
      fwdsp_processor_stop(old_tx);
   } else if (!graph_playback) {
      const char *previous = rr_rig_config_get(alias, "audio.sink");
      if (previous && *previous && g_ascii_strcasecmp(previous, "none")) {
         fwdsp_processor_stop(previous);
      }
   }
   Log(LOG_INFO, "audio.device", "Rig %s: reopening PCM endpoints (capture=%s, playback=%s, mode=%s)",
       alias ? alias : "(unknown)", capture, playback, generated ? "generated" : "legacy");
   const bool failed = start_rig_audio(radio, NULL);
   Log(failed ? LOG_WARN : LOG_INFO, "audio.device", "Rig %s: PCM endpoint reopen %s",
       alias ? alias : "(unknown)", failed ? "failed" : "completed");
   return failed;
}
bool rrserver_media_audio_reload_devices(void) {
   if (!rig.rigs || whos_talking() || g_atomic_int_get(&server_audio_stopping)) {
      return false;
   }
   Log(LOG_INFO, "audio.device", "Server audio device reload requested; closing existing capture/playback endpoints");
   shared_rx_stop();
   graph_capture_stop();
   graph_sinks_stop(); /* release endpoints before removing Pulse modules */
   Log(LOG_INFO, "audio.device", "Server audio endpoints closed; reopening configured PCM devices");
   const bool virtual_ok = server_virtual_devices_sync();
   const bool rigs_ok = !rr_rig_registry_foreach(rig.rigs, reload_rig_audio, NULL);
   const bool captures_ok = shared_rx_start();
   const bool graph_caps_ok = graph_capture_start();
   const bool sinks_ok = graph_sinks_start();
   Log((virtual_ok && rigs_ok && captures_ok && graph_caps_ok && sinks_ok) ? LOG_INFO : LOG_WARN,
       "audio.device", "Server audio device reload: virtual=%s rig_pcm=%s shared_capture=%s graph_mics=%s graph_speakers=%s",
       virtual_ok ? "ready" : "failed", rigs_ok ? "ready" : "failed",
       captures_ok ? "ready" : "failed", graph_caps_ok ? "ready" : "failed", sinks_ok ? "ready" : "failed");
   return virtual_ok && rigs_ok && captures_ok && graph_caps_ok && sinks_ok;
}
/* First-boot import: each configured rig gets its own page and graph
 * endpoint references. Generated physical selections become standalone
 * sound-card nodes; named fwdsp recipes stay shared. A validated, activated
 * document is persisted once without overwriting any saved graph. */
typedef struct {
   rr_audio_route_document_t *doc;
   unsigned migrated, failed, pages, imported;
} physical_migration_t;
/* Import each configured rig into its own page before attaching resources. */
static bool provision_config_rig(rr_server_rig_t *radio, void *opaque) {
   physical_migration_t *ctx=opaque;
   if (!radio || !ctx || !ctx->doc) return false;
   const char *alias=rr_rig_registry_alias(rig.rigs,radio);
   const char *uuid=rr_server_rig_id(radio);
   if (!alias || !uuid) {ctx->failed++; return false;}
   unsigned page=1;
   if (!rr_audio_route_document_provision_rig(ctx->doc,uuid,alias,&page)) {
      ctx->failed++;
      return false;
   }
   ctx->pages++;
   rr_audio_route_rig_t *entry=rr_audio_route_document_ensure(ctx->doc,uuid);
   if (!entry) {ctx->failed++; return false;}
   const char *source=rr_rig_config_get(alias,"audio.source");
   const char *sink=rr_rig_config_get(alias,"audio.sink");
   if (source && *source) {
      if (strlen(source)>=sizeof(entry->source_endpoint)) ctx->failed++;
      else {
         g_strlcpy(entry->source_endpoint,source,sizeof(entry->source_endpoint));
         ctx->imported++;
         if (g_str_has_prefix(source,"src.")) {
            char block[128];
            g_snprintf(block,sizeof(block),"%s.%s",alias,source);
            if (!rr_audio_route_page_move(ctx->doc,block,page)) ctx->failed++;
         }
      }
   }
   if (sink && *sink) {
      if (strlen(sink)>=sizeof(entry->sink_endpoint)) ctx->failed++;
      else {
         g_strlcpy(entry->sink_endpoint,sink,sizeof(entry->sink_endpoint));
         ctx->imported++;
         if (g_str_has_prefix(sink,"sink.")) {
            char block[128];
            g_snprintf(block,sizeof(block),"%s.%s",alias,sink);
            if (!rr_audio_route_page_move(ctx->doc,block,page)) ctx->failed++;
         }
      }
   }
   return false;
}
static bool warn_imported_config_rig(rr_server_rig_t *radio, void *unused) {
   (void)unused;
   const char *alias=rr_rig_registry_alias(rig.rigs,radio);
   const char *uuid=rr_server_rig_id(radio);
   if (!alias || !uuid) return false;
   for (unsigned direction=0;direction<2;++direction) {
      const bool sink=direction!=0;
      const char *key=sink ? "audio.sink" : "audio.source";
      const char *configured=rr_rig_config_get(alias,key);
      char endpoint[256];
      if (configured && *configured && rrserver_audio_routing_endpoint_for_rig(uuid,sink,endpoint,sizeof(endpoint)))
         Log(LOG_WARN,"routing","Rig %s: ignoring imported %s=%s from config; graph endpoint %s is authoritative",alias,key,configured,endpoint);
   }
   for (unsigned direction=0;direction<2;++direction) {
      const bool capture=direction==0;
      const bool wired=capture ? graph_capture_connected(uuid) : graph_playback_connected(uuid);
      const char *key=capture ? "audio.capture-device" : "audio.playback-device";
      const char *configured=rr_rig_config_get(alias,key);
      if (wired && configured && *configured)
         Log(LOG_WARN,"routing","Rig %s: ignoring imported %s=%s; graph sound-card wiring is authoritative",alias,key,configured);
   }
   return false;
}
static bool migrate_physical_rig(rr_server_rig_t *radio, void *opaque) {
   physical_migration_t *ctx = opaque;
   if (!radio || !ctx || !ctx->doc || !rr_server_rig_backend(radio) || !strcmp(rr_server_rig_backend(radio)->type->name, "bridge")) {
      return false;
   }
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   const char *uuid = rr_server_rig_id(radio);
   const char *mode = rr_rig_config_get(alias, "audio.pipeline-mode");
   if (!mode || !*mode) {
      mode = cfg_get("audio.pipeline-mode");
   }
   if (mode && g_ascii_strcasecmp(mode, "generated")) {
      return false;
   }
   const char *backend = rr_rig_config_get(alias, "audio.device-backend");
   if (!backend || !*backend) {
      backend = cfg_get("audio.device-backend");
   }
   const gboolean alsa = backend && !g_ascii_strcasecmp(backend, "alsa");
   const rrserver_audio_route_t state = rrserver_audio_routing_current_rig(uuid);
   const unsigned rate = server_audio_rate(radio);
   for (unsigned direction = 0; direction < 2; direction++) {
      const gboolean capture = direction == 0;
      char endpoint[128];
      const char *configured = rig_endpoint(radio, !capture, endpoint, sizeof(endpoint));
      if (!configured || (capture && !state.capture_to_rx) || (!capture && !state.tx_playback)) {
         continue;
      }
      if (capture && (!strcmp(configured, "src.pink") || !strcmp(configured, "src.tone") || !strcmp(configured, "src.tone660"))) {
         continue;
      }
      char chosen[256];
      const char *device = rrserver_audio_routing_device_for_rig(uuid, capture, chosen, sizeof(chosen))
                              ? chosen
                              : rr_rig_config_get(alias, capture ? "audio.capture-device" : "audio.playback-device");
      if (!device || !*device) {
         device = "default";
      }
      if (!g_ascii_strcasecmp(device, "none")) {
         continue;
      }
      char id[256];
      if (alsa && !g_str_has_prefix(device, "alsa:") && !g_str_has_prefix(device, "alsa://")) {
         g_snprintf(id, sizeof(id), "alsa:%s", device);
      } else {
         g_strlcpy(id, device, sizeof(id));
      }
      unsigned card = ctx->doc->capture_count;
      if (capture) {
         for (unsigned i = 0; i < ctx->doc->capture_count; i++) {
            if (!strcmp(ctx->doc->captures[i].name, id) && ctx->doc->captures[i].channels) {
               card = i;
               break;
            }
         }
      } else {
         for (unsigned i = 0; i < ctx->doc->capture_count; i++) {
            const rr_audio_route_capture_node_t *node = &ctx->doc->captures[i];
            if (node->sink_ref && !strcmp(ctx->doc->sinks[node->sink_ref - 1].name, id)) {
               card = i;
               break;
            }
            if (node->name[0] && !strcmp(node->name, id) && !node->sink_ref) {
               card = i;
               break;
            }
         }
      }
      if (card == ctx->doc->capture_count) {
         if (card >= RR_AUDIO_ROUTE_MAX_CAPTURES) {
            ctx->failed++;
            continue;
         }
         rr_audio_route_capture_node_t *node = &ctx->doc->captures[ctx->doc->capture_count++];
         memset(node, 0, sizeof(*node));
         node->x = capture ? 60. : 1230.;
         node->y = 120. + card * 140.;
      }
      rr_audio_route_capture_node_t *node = &ctx->doc->captures[card];
      if (capture) {
         if (ctx->doc->capture_edge_count + 2 > RR_AUDIO_ROUTE_MAX_CAPTURE_EDGES) {
            ctx->failed++;
            continue;
         }
         g_strlcpy(node->name, id, sizeof(node->name));
         if (!node->channels) {
            node->channels = 2;
            node->sample_rate_hz = rate;
         }
         const int side = rrserver_audio_routing_capture_channel(uuid);
         for (unsigned j = 0; j < 2; j++) {
            rr_audio_route_capture_edge_t *e = &ctx->doc->capture_edges[ctx->doc->capture_edge_count++];
            memset(e, 0, sizeof(*e));
            e->capture_index = card;
            e->source_channel = side >= 0 ? (unsigned)side : j;
            e->target_channel = j;
            e->gain_percent = 100;
            g_strlcpy(e->rig_uuid, uuid, sizeof(e->rig_uuid));
         }
      } else {
         if (ctx->doc->sink_edge_count + 2 > RR_AUDIO_ROUTE_MAX_SINK_EDGES || (!node->sink_ref && ctx->doc->sink_count >= RR_AUDIO_ROUTE_MAX_SINKS)) {
            ctx->failed++;
            continue;
         }
         unsigned width = (unsigned)rr_rig_config_get_int(alias, "audio.playback-channels", 2);
         unsigned left = (unsigned)rr_rig_config_get_int(alias, "audio.playback-left-channel", 0);
         unsigned right = (unsigned)rr_rig_config_get_int(alias, "audio.playback-right-channel", 1);
         if (width != 2 && width != 4 && width != 6 && width != 8) {
            width = 2;
         }
         if (left >= width || right >= width) {
            left = 0;
            right = 1;
         }
         if (!node->sink_ref) {
            unsigned si = ctx->doc->sink_count++;
            rr_audio_route_sink_node_t *sink = &ctx->doc->sinks[si];
            memset(sink, 0, sizeof(*sink));
            g_strlcpy(sink->name, id, sizeof(sink->name));
            sink->sample_rate_hz = rate;
            sink->channels = width;
            sink->x = node->x;
            sink->y = node->y;
            node->sink_ref = si + 1;
         }
         const unsigned si = node->sink_ref - 1;
         if (ctx->doc->sinks[si].sample_rate_hz != rate || left >= ctx->doc->sinks[si].channels || right >= ctx->doc->sinks[si].channels) {
            ctx->failed++;
            continue;
         }
         for (unsigned j = 0; j < 2; j++) {
            rr_audio_route_sink_edge_t *e = &ctx->doc->sink_edges[ctx->doc->sink_edge_count++];
            memset(e, 0, sizeof(*e));
            e->sink_index = si;
            e->source_channel = j;
            e->sink_channel = j ? right : left;
            e->gain_percent = 100;
            g_strlcpy(e->rig_uuid, uuid, sizeof(e->rig_uuid));
         }
      }
      /* A shared card has one owner page; use the first connected rig.
       * Later rigs reach it through the graph, not duplicated hardware. */
      const rr_audio_route_capture_node_t *placed=&ctx->doc->captures[card];
      const char *name=placed->name[0] ? placed->name :
          placed->sink_ref ? ctx->doc->sinks[placed->sink_ref-1].name : NULL;
      if (name) {
         char block[320], backend_id[128];
         g_snprintf(block,sizeof(block),"soundcard:%s",name);
         g_snprintf(backend_id,sizeof(backend_id),"%s.backend",alias);
         const unsigned page=rr_audio_route_page_of(ctx->doc,backend_id);
         if (rr_audio_route_page_of(ctx->doc,block)==1 &&
             !rr_audio_route_page_move(ctx->doc,block,page)) ctx->failed++;
      }
      ctx->migrated++;
   }
   return false;
}
static void migrate_physical_devices(rrserver_audio_load_result_t result) {
   /* A legacy manual graph may have explicitly enabled physical rig
    * routing too. Preserve those intentional routes; the migration only
    * operates when there are no authoritative graph-owned sound cards. */
   if (result==RR_SRV_AUDIO_ROUTE_SAVED) {
      if (rig.rigs) rr_rig_registry_foreach(rig.rigs,warn_imported_config_rig,NULL);
      return;
   }
   if (result!=RR_SRV_AUDIO_ROUTE_DEFAULT || !server_audio_use_engine || !rig.rigs) return;
   if (!cfg_get_bool("core.dynamic-config",true)) {
      Log(LOG_WARN,"routing","Config-to-graph import needs persistent core.dynamic-config=true; legacy file endpoints remain authoritative");
      return;
   }
   /* An explicit file graph is authoritative. Never silently create a
    * competing SQLite revision or rewrite an operator's manual layout. */
   const char *file=cfg_get("audio.routing.file");
   if (file && *file) return;
   char *snapshot = rrserver_audio_routing_snapshot();
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   const bool valid = snapshot && rr_audio_route_document_parse(snapshot, doc, NULL, 0);
   if (!valid || doc->capture_count || doc->sink_count) {
      g_free(snapshot);
      g_free(doc);
      return;
   }
   physical_migration_t ctx = {.doc = doc};
   rr_rig_registry_foreach(rig.rigs,provision_config_rig,&ctx);
   if (!ctx.failed) rr_rig_registry_foreach(rig.rigs,migrate_physical_rig,&ctx);
   if (!ctx.failed && ctx.pages) {
      char error[256]={0};
      char *text=rr_audio_route_document_format(doc);
      bool accepted=text && rrserver_audio_routing_document_validate(text,error,sizeof(error));
      /* Activate the already validated draft before making it permanent. */
      if (accepted) accepted=rrserver_audio_routing_apply(text);
      if (accepted) accepted=rrserver_audio_routing_import_save(text);
      if (!accepted) {
         (void)rrserver_audio_routing_apply(snapshot);
         Log(LOG_WARN,"routing","Config graph import failed (%s); preserving original routing and legacy configuration",
             error[0] ? error : "validation, persistence or activation");
      } else {
         Log(LOG_INFO,"routing","Imported %u rig pages, %u explicit fwdsp endpoints and %u physical routes; saved graph is authoritative",
             ctx.pages,ctx.imported,ctx.migrated);
         rr_rig_registry_foreach(rig.rigs,warn_imported_config_rig,NULL);
      }
      g_free(text);
   } else if (ctx.failed) {
      Log(LOG_WARN,"routing","Config graph import incomplete (%u failed); original graph and legacy settings preserved",ctx.failed);
   }
   g_free(snapshot);
   g_free(doc);
}
void rrserver_media_audio_routing_init(void) {
   server_audio_use_engine = cfg_get_bool("audio.routing.use-engine", true);
   rrserver_serial_modem_pcm_set_output(server_audio_modem_source, NULL);
   int selected = cfg_get_int("audio.device-rate", 48000);
   server_audio_default_rate = (selected == 44100 || selected == 48000) ? (unsigned)selected : 48000u;
   if (selected != 44100 && selected != 48000) {
      Log(LOG_WARN, "routing", "Invalid audio.device-rate=%d; using 48000", selected);
   }
   bool automatic = cfg_get_bool("audio.routing.auto", true);
   rrserver_audio_load_result_t result = rrserver_audio_routing_load(automatic);
   if (result == RR_SRV_AUDIO_ROUTE_INVALID || result == RR_SRV_AUDIO_ROUTE_DB_ERROR) {
      Log(LOG_WARN, "routing",
          "Server audio graph could not be restored (%s); "
          "using configured defaults; saved graph has not been overwritten",
          result == RR_SRV_AUDIO_ROUTE_INVALID ? "invalid snapshot" : "database error");
   } else {
      Log(LOG_INFO, "routing", "Server audio graph: %s",
          result == RR_SRV_AUDIO_ROUTE_SAVED ? "restored from SQLite"
          : automatic                        ? "automatic first-boot RX routing"
                                             : "manual first-boot RX routing");
   }
   migrate_physical_devices(result);
}

bool rrserver_media_audio_init(void) {
   if (!rig.rigs) {
      return false;
   }
   /* Host-local card profiles are restored before fwdsp devices exist.
    * Discovery alone never opens or shares capture streams. */
   Log(LOG_INFO, "audio.device", "Initializing server PCM audio: alsa=%s pulse=%s",
       rr_audio_host_available("alsa") ? "loaded" : "unavailable",
       rr_audio_host_available("pulse") ? "loaded" : "unavailable");
   unsigned changed = 0, failed = 0;
   rr_audio_pulse_restore_profiles(rrserver_audio_card_profile_setting, &changed, &failed);
   if (changed || failed) {
      Log(failed ? LOG_WARN : LOG_INFO, "audio.device", "Server Pulse card profiles: %u restored, %u failed", changed, failed);
   }
   const bool virtual_ok = server_virtual_devices_sync();
   const bool rigs_ok = !rr_rig_registry_foreach(rig.rigs, start_rig_audio, NULL);
   const bool captures_ok = shared_rx_start();
   const bool graph_caps_ok = graph_capture_start();
   const bool sinks_ok = graph_sinks_start();
   Log((virtual_ok && rigs_ok && captures_ok && graph_caps_ok && sinks_ok) ? LOG_INFO : LOG_WARN,
       "audio.device", "Server audio startup: virtual=%s rig_pcm=%s shared_capture=%s graph_mics=%s graph_speakers=%s",
       virtual_ok ? "ready" : "failed", rigs_ok ? "ready" : "failed",
       captures_ok ? "ready" : "failed", graph_caps_ok ? "ready" : "failed", sinks_ok ? "ready" : "failed");
   return virtual_ok && rigs_ok && captures_ok && graph_caps_ok && sinks_ok;
}

static bool media_record_log_transition(const char *uuid, bool active) {
   if (!uuid || !*uuid) {
      return true;
   }
   struct media_record_log_state *slot = NULL;

   for (int i = 0; i < MAX_MEDIA_CHANNELS; i++) {
      if (!media_record_logs[i].uuid[0] && !slot) {
         slot = &media_record_logs[i];
      }

      if (media_record_logs[i].uuid[0] && !strcmp(media_record_logs[i].uuid, uuid)) {
         slot = &media_record_logs[i];
         break;
      }
   }

   if (!slot) {
      return true;
   }

   if (!slot->uuid[0]) {
      snprintf(slot->uuid, sizeof(slot->uuid), "%s", uuid);
   }

   if (slot->active == active) {
      return false;
   }
   slot->active = active;

   return true;
}

// Recording direction describes the radio, not the encoder/decoder process.
static void media_record_channel(struct rr_mediachan *channel, rrconn_t *talker, bool start, const char *recording_id) {
   bool tx = channel->direction == RR_BINFRAME_DIR_TX;

   if (!channel->codec[0]) {
      if (start) {
         char description[512];
         Log(LOG_DEBUG, "record", "No %s codec selected for channel %s; recording not armed", tx ? "TX" : "RX",
             media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));
      }

      return;
   }

   if (!fwdsp_find_channel_instance(channel->codec, !tx, channel->uuid)) {
      if (start) {
         char description[512];
         Log(LOG_DEBUG, "record", "No fwdsp pipeline for %s channel %s; recording not armed", tx ? "TX" : "RX",
             media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));
      }

      return;
   }

   if (start && !rrserver_recording_enabled(tx)) {
      return;
   }

   if (start && !tx) {
      if (!media_always_record(channel) && http_count_clients() == 0) {
         return;
      }
   }

   if (start && tx && (!talker || !talker->chatname[0])) {
      return;
   }
   const char *record_file =
      tx ? rr_ptt_recording_file(channel->vfo == RR_BINFRAME_VFO_NA && talker ? (rr_vfo_t)(talker->ptt_vfo - 'A') : (rr_vfo_t)channel->vfo) : NULL;
   bool failed = start ? fwdsp_cmd_start_record_named_file(channel->codec, !tx, channel->uuid, tx ? talker->chatname : "radio", tx, recording_id, record_file)
                       : fwdsp_cmd_stop_record_channel(channel->codec, !tx, channel->uuid);

   if (failed) {
      char description[512];
      Log(LOG_WARN, "record", "Unable to %s recording for channel %s", start ? "start" : "stop",
          media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));
   } else {
      if (media_record_log_transition(channel->uuid, start)) {
         char description[512];
         Log(LOG_INFO, "record", "%s %s recording for channel %s (%s)%s", start ? "Armed" : "Stopped", (tx ? "TX" : "RX"),
             media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)), channel->codec,
             (start ? "; file is created when samples arrive" : ""));
      }
   }
}

// Keep RX recording tied to actual client demand. Codec processes can linger
// after a client disconnects, so the periodic server tick also stops an RX
// recorder that no longer has a listener and starts one when a client returns.
void rrserver_media_recording_tick(void) {
   bool clients = http_count_clients() > 0;

   for (int i = 0; i < MAX_MEDIA_CHANNELS; i++) {
      struct rr_mediachan *channel = &media_channels[i];

      if (!channel->uuid[0] || channel->subsystem != RR_BINFRAME_SUBSYS_AUDIO || channel->direction != RR_BINFRAME_DIR_RX || !channel->codec[0] ||
          !fwdsp_find_channel_instance(channel->codec, true, channel->uuid)) {
         continue;
      }

      bool always = media_always_record(channel);
      bool recording = rrserver_recording_enabled(false);

      if (!recording || (!always && !clients)) {
         fwdsp_cmd_stop_record_channel(channel->codec, true, channel->uuid);
      } else {
         media_record_channel(channel, NULL, true, NULL);
      }
   }
}

void rrserver_media_record_ptt(rr_vfo_t vfo, bool ptt, rrconn_t *talker, const char *recording_id) {
   if (vfo < VFO_A || vfo >= MAX_VFOS) {
      return;
   }
   struct rr_mediachan *channel =
      media_chan_find(RR_BINFRAME_SUBSYS_AUDIO, RR_BINFRAME_DIR_TX, (uint8_t)vfo, rig.ptt_rig ? rr_rig_registry_media_index(rig.rigs, rig.ptt_rig) : 0);

   if (!channel) {
      channel = media_chan_find(RR_BINFRAME_SUBSYS_AUDIO, RR_BINFRAME_DIR_TX, RR_BINFRAME_VFO_NA,
                                rig.ptt_rig ? rr_rig_registry_media_index(rig.rigs, rig.ptt_rig) : 0);
   }

   if (channel) {
      media_record_channel(channel, talker, ptt, recording_id);
   }
}

// TX decoders are normally prewarmed when the client subscribes so the first
// PTT frame does not pay GStreamer startup latency. Keep this fallback for a
// decoder that exited or a channel that was activated without a subscription.
bool rrserver_media_activate_ptt(rr_vfo_t vfo, rrconn_t *talker) {
   if (vfo < VFO_A || vfo >= MAX_VFOS) {
      return false;
   }
   struct rr_mediachan *channel =
      media_chan_find(RR_BINFRAME_SUBSYS_AUDIO, RR_BINFRAME_DIR_TX, (uint8_t)vfo, rig.ptt_rig ? rr_rig_registry_media_index(rig.rigs, rig.ptt_rig) : 0);

   if (!channel) {
      channel = media_chan_find(RR_BINFRAME_SUBSYS_AUDIO, RR_BINFRAME_DIR_TX, RR_BINFRAME_VFO_NA,
                                rig.ptt_rig ? rr_rig_registry_media_index(rig.rigs, rig.ptt_rig) : 0);
   }

   if (!channel || !channel->codec[0]) {
      Log(LOG_WARN, "ws.media", "PTT on VFO %s has no negotiated TX codec", vfo_name(vfo));

      return false;
   }

   if (!fwdsp_find_channel_instance(channel->codec, false, channel->uuid)) {
      int chan_id = fwdsp_codec_switch(NULL, channel->codec, false, channel->uuid);

      if (chan_id < 0) {
         char description[512];
         Log(LOG_CRIT, "ws.media", "Failed to activate TX decoder %s.rx for %s", channel->codec,
             media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));

         return false;
      }
      Log(LOG_INFO, "ws.media", "Activated fallback TX decoder %s.rx (chan %d) for %s", channel->codec, chan_id, (talker ? talker->chatname : "unknown"));
   }

   if (!fwdsp_codec_set_pcm_callback(channel->codec, channel->uuid, rrserver_talker_pcm, NULL)) {
      char description[512];
      Log(LOG_CRIT, "ws.media", "Unable to connect decoded TX PCM from %s to sink.rig0",
          media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));

      return false;
   }

   return true;
}

struct media_setup_context {
   rr_server_rig_t *radio;
   int made;
   bool rx_per_vfo, tx_per_vfo;
};

/* UUIDv8-style deterministic ID for persistent media resources. Scope is the stored node or rig UUID; role identifies its stable logical stream. */
bool rrserver_media_uuid_assign(struct rr_mediachan *channel, const char *scope_uuid, const char *role) {
   if (!channel || !scope_uuid || !*scope_uuid || !role || !*role) {
      return false;
   }
   char *key = g_strdup_printf("rustyrig.media/%s/%s", scope_uuid, role);

   if (!key) {
      return false;
   }
   char *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, key, -1);
   g_free(key);

   if (!digest) {
      return false;
   }
   g_snprintf(channel->uuid, sizeof(channel->uuid), "%.8s-%.4s-8%.3s-8%.3s-%.12s", digest, digest + 8, digest + 13, digest + 17, digest + 20);
   g_free(digest);

   return true;
}

bool rrserver_media_uuid_assign_node(struct rr_mediachan *channel, const char *role) {
   const char *node = rig.rigs ? rr_rig_registry_node(rig.rigs) : NULL;

   return rrserver_media_uuid_assign(channel, node, role);
}

/* A locally hosted SDR slice is a first-class RX media endpoint.
 * Its mixer and encoder are never shared with rig/bridge/other SDR hosts.
 * Only physical I/Q acquisition may be shared across slices. */
#define RR_SERVER_SDR_MEDIA_MAX 8u
typedef struct {
   char name[64];
   char uuid[64];
   rr_audio_engine_t *mix;
} rr_server_sdr_media_t;
static rr_server_sdr_media_t sdr_media[RR_SERVER_SDR_MEDIA_MAX];

/* A hardware IQ capture has exactly one waterfall endpoint, independently
 * of however many virtual audio/DDC slices it exposes. */
typedef struct {
   char base[32], uuid[64];
} rr_server_sdr_rf_t;
static rr_server_sdr_rf_t sdr_rf[RR_SERVER_SDR_MEDIA_MAX];

static rr_server_sdr_rf_t *sdr_rf_find(const char *base) {
   if (!base || !*base) {
      return NULL;
   }
   for (unsigned i = 0; i < RR_SERVER_SDR_MEDIA_MAX; i++) {
      if (!strcmp(sdr_rf[i].base, base)) {
         return &sdr_rf[i];
      }
   }
   return NULL;
}
bool rrserver_media_sdr_waterfall_register(const char *base, const char *room) {
   if (!base || !*base || strlen(base) >= sizeof(sdr_rf[0].base) || !room || !*room) {
      return false;
   }
   if (sdr_rf_find(base)) {
      return true;
   }
   unsigned slot = 0;
   while (slot < RR_SERVER_SDR_MEDIA_MAX && sdr_rf[slot].base[0]) {
      slot++;
   }
   if (slot == RR_SERVER_SDR_MEDIA_MAX) {
      return false;
   }
   struct rr_mediachan *channel =
      media_chan_add(RR_BINFRAME_SUBSYS_WATERFALL, RR_BINFRAME_DIR_RX, (uint8_t)slot, RR_BINFRAME_RIG_NA, RR_RF_WIRE_CODEC, "Full physical SDR RF passband");
   if (!channel) {
      return false;
   }
   char role[80];
   g_snprintf(role, sizeof(role), "sdr.%s.waterfall", base);
   if (!rrserver_media_uuid_assign_node(channel, role)) {
      media_chan_remove(channel->uuid);
      return false;
   }
   g_snprintf(channel->name, sizeof(channel->name), "%s.waterfall", base);
   g_strlcpy(channel->room, room, sizeof(channel->room));
   g_strlcpy(sdr_rf[slot].uuid, channel->uuid, sizeof(sdr_rf[slot].uuid));
   g_strlcpy(sdr_rf[slot].base, base, sizeof(sdr_rf[slot].base));
   media_send_available_all(NULL);
   return true;
}
void rrserver_media_sdr_waterfall_remove(const char *base) {
   rr_server_sdr_rf_t *rf = sdr_rf_find(base);
   if (!rf) {
      return;
   }
   struct rr_mediachan *channel = media_chan_find_uuid(rf->uuid);
   if (channel) {
      media_send_chan_removed_all(channel);
      media_chan_remove(rf->uuid);
   }
   memset(rf, 0, sizeof(*rf));
}
bool rrserver_media_sdr_waterfall_requested(const char *base) {
   rr_server_sdr_rf_t *rf = sdr_rf_find(base);
   struct rr_mediachan *channel = rf ? media_chan_find_uuid(rf->uuid) : NULL;
   return channel && ws_media_channel_has_subscribers(channel);
}
bool rrserver_media_sdr_waterfall_push(const char *base, const rr_bridge_spectrum_row *row) {
   rr_server_sdr_rf_t *rf = sdr_rf_find(base);
   struct rr_mediachan *channel = rf ? media_chan_find_uuid(rf->uuid) : NULL;
   uint8_t packet[RR_RF_WIRE_LEN];
   if (!channel || !rr_bridge_spectrum_valid(row) || !ws_media_channel_has_subscribers(channel) || !rr_rf_wire_pack(packet, row)) {
      return false;
   }
   return ws_media_broadcast_subscribed(channel, packet, sizeof(packet), RR_RF_WIRE_CODEC);
}

static void sdr_media_output(const int16_t *stereo, size_t frames, void *userdata) {
   rr_server_sdr_media_t *slot = userdata;
   if (!slot || !slot->name[0] || !stereo || frames != 320 || !rrserver_audio_routing_sdr_edge(slot->name, 1) ||
       !rrserver_audio_routing_sdr_edge(slot->name, 2)) {
      return;
   }
   struct rr_mediachan *channel = media_chan_find_uuid(slot->uuid);
   if (!channel || channel->subsystem != RR_BINFRAME_SUBSYS_AUDIO || channel->direction != RR_BINFRAME_DIR_RX || !channel->codec[0] ||
       !ws_media_channel_has_subscribers(channel)) {
      return;
   }
   if (channel->codec[3] == 'T' || channel->codec[3] == 'P') {
      return;
   }
   int16_t mono[320];
   for (size_t i = 0; i < frames; i++) {
      mono[i] = (int16_t)(((int32_t)stereo[2 * i] + stereo[2 * i + 1]) / 2);
   }
   if (!fwdsp_find_channel_instance(channel->codec, true, channel->uuid) && fwdsp_codec_start(channel->codec, true, channel->uuid) < 0) {
      return;
   }
   if (!fwdsp_write_channel_samples(channel->codec, true, channel->uuid, mono, sizeof(mono))) {
      /* The receiver remains independently buffered; a failed encoder
       * cannot feed another slice's PCM transport or rig mixer. */
      return;
   }
}
bool rrserver_media_sdr_room(const char *slice_name, char *room, size_t capacity) {
   if (!slice_name || !*slice_name || !room || capacity < 14) {
      return false;
   }
   for (unsigned i = 0; i < RR_SERVER_SDR_MEDIA_MAX; i++) {
      if (strcmp(sdr_media[i].name, slice_name)) {
         continue;
      }
      g_snprintf(room, capacity, "#sdr-%08x", g_str_hash(slice_name));
      return true;
   }
   return false;
}
bool rrserver_media_sdr_room_active(const char *room) {
   if (!room || strlen(room) != 13 || g_ascii_strncasecmp(room, "#sdr-", 5)) {
      return false;
   }
   char candidate[32];
   for (unsigned i = 0; i < RR_SERVER_SDR_MEDIA_MAX; i++) {
      if (!sdr_media[i].name[0]) {
         continue;
      }
      g_snprintf(candidate, sizeof(candidate), "#sdr-%08x", g_str_hash(sdr_media[i].name));
      if (!g_ascii_strcasecmp(room, candidate)) {
         return true;
      }
   }
   return false;
}
bool rrserver_media_sdr_register(const char *slice_name) {
   if (!slice_name || !*slice_name || strlen(slice_name) >= 64) {
      return false;
   }
   for (unsigned i = 0; i < RR_SERVER_SDR_MEDIA_MAX; i++) {
      if (!strcmp(sdr_media[i].name, slice_name)) {
         return true;
      }
   }
   unsigned free_slot = RR_SERVER_SDR_MEDIA_MAX;
   for (unsigned i = 0; i < RR_SERVER_SDR_MEDIA_MAX; i++) {
      if (!sdr_media[i].name[0]) {
         free_slot = i;
         break;
      }
   }
   if (free_slot == RR_SERVER_SDR_MEDIA_MAX) {
      return false;
   }
   rr_server_sdr_media_t *slot = &sdr_media[free_slot];
   /* Use RIG_NA and a private VFO discriminator: media routing must never
    * collide with a physical rig's channel or inherit its PTT privileges. */
   struct rr_mediachan *channel = media_chan_add(RR_BINFRAME_SUBSYS_AUDIO, RR_BINFRAME_DIR_RX, (uint8_t)free_slot, RR_BINFRAME_RIG_NA, NULL, slice_name);
   if (!channel) {
      return false;
   }
   char role[96];
   g_snprintf(role, sizeof(role), "sdr.%s.rx", slice_name);
   if (!rrserver_media_uuid_assign_node(channel, role)) {
      return false;
   }
   g_snprintf(channel->name, sizeof(channel->name), "%s.transport.rx", slice_name);
   /* Normal SDR room namespace. A listener explicitly joins its room,
    * then subscribes to this UUID; no rig room membership is borrowed. */
   g_snprintf(channel->room, sizeof(channel->room), "#sdr-%08x", g_str_hash(slice_name));
   g_strlcpy(slot->uuid, channel->uuid, sizeof(slot->uuid));
   g_strlcpy(slot->name, slice_name, sizeof(slot->name));
   slot->mix = rr_audio_engine_new(sdr_media_output, slot);
   if (!slot->mix || !rr_audio_engine_add_stream(slot->mix, "rx.pcm") || !rr_audio_engine_start(slot->mix)) {
      rr_audio_engine_free(slot->mix);
      slot->mix = NULL;
      media_chan_remove(slot->uuid);
      memset(slot, 0, sizeof(*slot));
      return false;
   }
   for (rrconn_t *client = http_client_list; client; client = client->next) {
      if (rrserver_client_is_connected(client) && !client->is_server) {
         media_send_available(client, channel);
      }
   }
   Log(LOG_INFO, "sdr.media", "Independent RX media %s channel=%s room=%s", slice_name, slot->uuid, channel->room);
   return true;
}
void rrserver_media_sdr_remove(const char *slice_name) {
   if (!slice_name) {
      return;
   }
   for (unsigned i = 0; i < RR_SERVER_SDR_MEDIA_MAX; i++) {
      rr_server_sdr_media_t *slot = &sdr_media[i];
      if (strcmp(slot->name, slice_name)) {
         continue;
      }
      /* Stop and join the 16 kHz mixer before retiring its channel. */
      if (slot->mix) {
         rr_audio_engine_free(slot->mix);
         slot->mix = NULL;
      }
      struct rr_mediachan *channel = media_chan_find_uuid(slot->uuid);
      if (channel) {
         media_send_chan_removed_all(channel);
         media_chan_remove(slot->uuid);
      }
      memset(slot, 0, sizeof(*slot));
      return;
   }
}
bool rrserver_media_sdr_push(const char *slice_name, const void *pcm, size_t bytes) {
   if (!slice_name || !pcm || !bytes || (bytes & 1u)) {
      return false;
   }
   for (unsigned i = 0; i < RR_SERVER_SDR_MEDIA_MAX; i++) {
      rr_server_sdr_media_t *slot = &sdr_media[i];
      if (!strcmp(slot->name, slice_name) && slot->mix) {
         if (!rrserver_audio_routing_sdr_edge(slice_name, 0)) {
            return true;
         }
         return rr_audio_engine_push(slot->mix, "rx.pcm", pcm, bytes / sizeof(int16_t));
      }
   }
   return false;
}

static bool media_assign_stable_uuid(struct rr_mediachan *channel, const char *rig_uuid, const char *vfo_uuid, bool tx) {
   char *role = g_strdup_printf("audio.%s.%s", tx ? "tx" : "rx", vfo_uuid ? vfo_uuid : "shared");

   if (!role) {
      return false;
   }
   bool ok = rrserver_media_uuid_assign(channel, rig_uuid, role);
   g_free(role);

   return ok;
}

static bool media_setup_vfo(rr_server_vfo_t *vfo, void *user) {
   struct media_setup_context *ctx = user;

   if (!ctx->rx_per_vfo && !ctx->tx_per_vfo && ctx->made) {
      return false;
   }
   rr_vfo_t index;

   const rr_backend_t *instance = rr_server_rig_backend(ctx->radio);
   if (!rr_server_vfo_native_index(vfo, &index) || (instance && !rr_backend_vfo_supported(ctx->radio, vfo))) {
      return false;
   }
   const char *alias = rr_rig_registry_public_alias(rig.rigs, ctx->radio);
   const char *room = rr_rig_registry_room(rig.rigs, ctx->radio);

   if (!room) {
      return true;
   }
   uint8_t rig_index = rr_rig_registry_media_index(rig.rigs, ctx->radio);

   for (int tx = 0; tx < 2; tx++) {
      const char *backend_name = instance && instance->type ? instance->type->name : rr_rig_config_get(alias, "backend");
      if (tx && backend_name && !strcmp(backend_name, "bridge")) {
         continue;
      }
      bool per_vfo = tx ? ctx->tx_per_vfo : ctx->rx_per_vfo;

      if (ctx->made && !per_vfo) {
         continue;
      }
      char descr[128];

      if (per_vfo) {
         snprintf(descr, sizeof(descr), "%s audio %s (VFO %s route)", tx ? "TX" : "RX", alias, rr_server_vfo_alias(vfo));
      } else {
         snprintf(descr, sizeof(descr), "%s audio %s (shared rig audio)", tx ? "TX" : "RX", alias);
      }
      struct rr_mediachan *cp =
         media_chan_add(RR_BINFRAME_SUBSYS_AUDIO, tx ? RR_BINFRAME_DIR_TX : RR_BINFRAME_DIR_RX, per_vfo ? index : RR_BINFRAME_VFO_NA, rig_index, NULL, descr);

      if (!cp || !media_assign_stable_uuid(cp, rr_server_rig_id(ctx->radio), per_vfo ? rr_server_vfo_id(vfo) : NULL, tx != 0)) {
         return true;
      }
      snprintf(cp->room, sizeof(cp->room), "%s", room);
      snprintf(cp->rig_uuid, sizeof(cp->rig_uuid), "%s", rr_server_rig_id(ctx->radio));

      if (per_vfo) {
         snprintf(cp->vfo_uuid, sizeof(cp->vfo_uuid), "%s", rr_server_vfo_id(vfo));
         snprintf(cp->name, sizeof(cp->name), "%s.vfo_%s.%s", alias, rr_server_vfo_alias(vfo), tx ? "tx" : "rx");
      } else {
         snprintf(cp->name, sizeof(cp->name), "%s.%s", alias, tx ? "tx" : "rx");
      }
   }

   ctx->made++;

   return false;
}

static bool media_setup_rig(rr_server_rig_t *radio, void *user) {
   int *made = user;
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   bool per_vfo = rr_rig_config_get_bool(alias, "audio.per-vfo", false);
   struct media_setup_context ctx = {.radio = radio,
                                     .rx_per_vfo = rr_rig_config_get_bool(alias, "audio.rx.per-vfo", per_vfo),
                                     .tx_per_vfo = rr_rig_config_get_bool(alias, "audio.tx.per-vfo", per_vfo)};
   bool failed = rr_server_vfo_foreach(radio, media_setup_vfo, &ctx);
   *made += ctx.made;

   return failed;
}

bool rrserver_media_add_rig(rr_server_rig_t *radio) {
   int made = 0;

   return media_setup_rig(radio, &made);
}

bool rrserver_media_init(void) {
   int made = 0;

   if (rr_rig_registry_foreach(rig.rigs, media_setup_rig, &made)) {
      Log(LOG_CRIT, "ws.media", "Unable to provision all rig media channels");

      return true;
   }
   Log(LOG_INFO, "ws.media", "Provisioned audio routes for %d rig VFO(s)", made);

   return false;
}

// Push media.available for every channel to one client. Fired from the
// auth sequence via the send-media-channels event.
static void rrserver_handle_send_media_channels(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!cptr) {
      return;
   }
   media_send_available_all(cptr);
}

// Remove a media channel by uuid and tell every connected client it went
// away. Fired from the remove-media-channel event; data is the channel uuid.
static void rrserver_handle_remove_media_channel(const char *event, const char *data, rrconn_t *cptr, void *user) {
   const char *uuid = (data ? (const char *)data : "");
   struct rr_mediachan *cp = media_chan_find_uuid(uuid);

   if (!cp) {
      Log(LOG_WARN, "ws.media", "remove-media-channel: unknown uuid |%s|", uuid);

      return;
   }
   // Tell every client before the channel (and its uuid) goes away
   media_send_chan_removed_all(cp);
   media_chan_remove(uuid);
}

// A client selected a codec for one direction (fired by ws.mediachan.c from
// media.cmd: codec). Spawn (or ref up) the fwdsp pipeline for that codec.
// data is a dict: media.codec, media.dir, optional media.chan-uuid.
static void rrserver_handle_codec_select(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!data) {
      return;
   }
   // event_emit_dict() JSON-encodes the payload, so parse it back here
   dict *d = json2dict(data);

   if (!d) {
      Log(LOG_WARN, "ws.media", "codec-select with unparseable payload");

      return;
   }
   const char *codec = dict_get(d, "media.codec", NULL);
   const char *old_codec = dict_get(d, "media.old-codec", NULL);
   const char *channel_uuid = dict_get(d, "media.chan-uuid", NULL);
   struct rr_mediachan *channel = channel_uuid ? media_chan_find_uuid(channel_uuid) : NULL;

   if (!codec || strlen(codec) != 4 || !channel) {
      Log(LOG_WARN, "ws.media", "codec-select without a valid codec/channel");
      dict_free(d);

      return;
   }

   if (channel->subsystem != RR_BINFRAME_SUBSYS_AUDIO) {
      dict_free(d);

      return;
   }

   /* All listeners of this UUID share its encoder. Reasserting the active format must not restart that encoder or interrupt other listeners. */
   if (old_codec && !strncmp(old_codec, codec, 4)) {
      dict_free(d);

      return;
   }
   // Media direction is from the client's point of view. Server RX-channel
   // delivery therefore needs an encoder (fwdsp tx mode), while client TX
   // media needs a decoder (fwdsp rx mode).
   bool fwdsp_tx = (channel->direction == RR_BINFRAME_DIR_RX);
   rrconn_t *talker = whos_talking();
   // A codec switch changes the stream format and therefore starts a new
   // recording segment. Stop the old recorder explicitly before replacing the
   // fwdsp process; warm encoders otherwise keep a paused recorder alive
   // during fwdsp.hangtime. Keep the PTT ID for the replacement segment so
   // one PTT row still finds every file belonging to that transmission.
   bool codec_changed = old_codec && strlen(old_codec) == 4 && strncmp(old_codec, codec, 4) != 0;

   if (codec_changed) {
      fwdsp_cmd_stop_record_channel(old_codec, fwdsp_tx, channel->uuid);
   }
   int chan_id = fwdsp_codec_switch(old_codec, codec, fwdsp_tx, channel->uuid);

   if (chan_id < 0) {
      char description[512];
      Log(LOG_CRIT, "ws.media", "Failed to switch fwdsp pipeline to %s.%s for %s", codec, (fwdsp_tx ? "tx" : "rx"),
          media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));
      dict_free(d);

      return;
   }

   if (channel->direction == RR_BINFRAME_DIR_TX && !fwdsp_codec_set_pcm_callback(codec, channel->uuid, rrserver_talker_pcm, NULL)) {
      char description[512];
      Log(LOG_CRIT, "ws.media", "Unable to connect prewarmed TX decoder for %s",
          media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));
      dict_free(d);

      return;
   }

   const char *recording_id =
      channel->direction == RR_BINFRAME_DIR_TX
         ? rr_ptt_recording_id(channel->vfo == RR_BINFRAME_VFO_NA && talker ? (rr_vfo_t)(talker->ptt_vfo - 'A') : (rr_vfo_t)channel->vfo)
         : NULL;

   if (channel->direction == RR_BINFRAME_DIR_RX ||
       (talker && !strcasecmp(talker->ptt_room, channel->room) && (channel->vfo == RR_BINFRAME_VFO_NA || talker->ptt_vfo == 'A' + channel->vfo))) {
      media_record_channel(channel, talker, true, recording_id);
   }

   char description[512];
   Log(LOG_INFO, "ws.media", "Active fwdsp pipeline %s.%s (chan %d) for %s channel %s", codec, (fwdsp_tx ? "tx" : "rx"), chan_id, (cptr ? cptr->chatname : "?"),
       media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));
   dict_free(d);
}

// Late subscribers need container/codec headers before the next media packet.
static void rrserver_media_talker_frame(const char *event, const void *payload, size_t len, rrconn_t *cptr, void *user) {
   (void)event;
   (void)user;
   struct rr_binframe frame;

   if (!cptr || rr_binframe_parse(payload, len, &frame) < 0) {
      return;
   }
   struct rr_mediachan *channel = media_chan_find(frame.hdr.subsystem, frame.hdr.direction, frame.hdr.vfo, frame.hdr.rig);

   if (!channel || !channel->codec[0] || !media_client_in_channel_room(cptr, channel)) {
      return;
   }

   if (rig.ptt_rig && strcmp(channel->rig_uuid, rr_server_rig_id(rig.ptt_rig))) {
      return;
   }

   bool discontinuity;
   dict *feedback = NULL;

   if (!rr_media_observe(cptr, &frame.hdr, mono_us(), &discontinuity, &feedback)) {
      return;
   }

   if (feedback) {
      ws_send_dict(NULL, cptr, feedback, WEBSOCKET_OP_TEXT);
      dict_free(feedback);
   }

   if (!fwdsp_write_audio_samples(channel->codec, channel->uuid, frame.data, frame.len, discontinuity)) {
      char description[512];
      Log(LOG_WARN, "pcm.hub", "Unable to decode incoming TX audio for %s on channel %s", cptr->chatname,
          media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));
   }
}

static void rrserver_media_subscribed(const char *event, const char *data, rrconn_t *cptr, void *user) {
   dict *d = data ? json2dict(data) : NULL;
   const char *uuid = d ? dict_get(d, "media.chan-uuid", NULL) : NULL;
   struct rr_mediachan *channel = uuid ? media_chan_find_uuid(uuid) : NULL;

   /* Prewarm both audio directions as soon as subscription and codec are confirmed. The subscriber sweep keeps these processes referenced while the client
    * remains attached, so first audio and first PTT do not pay GStreamer startup latency. */
   if (channel && channel->subsystem == RR_BINFRAME_SUBSYS_AUDIO && channel->codec[0]) {
      bool fwdsp_tx = channel->direction == RR_BINFRAME_DIR_RX;
      struct fwdsp_subproc *sp = fwdsp_find_channel_instance(channel->codec, fwdsp_tx, channel->uuid);
      int chan_id = sp ? sp->chan_id : fwdsp_codec_start(channel->codec, fwdsp_tx, channel->uuid);

      if (chan_id < 0) {
         char description[512];
         Log(LOG_CRIT, "ws.media", "Failed to prewarm subscribed %s %s.%s for %s", channel->direction == RR_BINFRAME_DIR_RX ? "RX encoder" : "TX decoder",
             channel->codec, fwdsp_tx ? "tx" : "rx", media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));
      } else {
         if (channel->direction == RR_BINFRAME_DIR_TX && !fwdsp_codec_set_pcm_callback(channel->codec, channel->uuid, rrserver_talker_pcm, NULL)) {
            char description[512];
            Log(LOG_CRIT, "ws.media", "Unable to connect prewarmed TX decoder for %s",
                media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));
         }

         if (channel->direction == RR_BINFRAME_DIR_RX) {
            media_record_channel(channel, NULL, true, NULL);
         }

         if (!sp) {
            char description[512];
            Log(LOG_INFO, "ws.media", "Prewarmed subscribed %s %s.%s (chan %d) for %s", channel->direction == RR_BINFRAME_DIR_RX ? "RX encoder" : "TX decoder",
                channel->codec, fwdsp_tx ? "tx" : "rx", chan_id, media_chan_description(channel, cfg_get("station.name"), description, sizeof(description)));
         }
      }
   }

   if (channel && cptr) {
      fwdsp_send_stream_headers(channel->uuid, cptr);
   }

   if (d) {
      dict_free(d);
   }
}

static void rrserver_media_quality_hint(const char *event, const char *data, rrconn_t *cptr, void *user) {
   (void)event;
   (void)cptr;
   (void)user;
   dict *hint = data ? json2dict(data) : NULL;

   if (!hint) {
      return;
   }
   struct rr_mediachan *channel = media_chan_find(dict_get_uint(hint, "media.subsys", 0), dict_get_uint(hint, "media.direction", 0),
                                                  dict_get_uint(hint, "media.vfo", 255), dict_get_uint(hint, "media.rig", 255));

   if (channel && channel->subsystem == RR_BINFRAME_SUBSYS_AUDIO) {
      unsigned quality = 100;
      u_int32_t id = (u_int32_t)(channel - media_channels) + 1;

      for (rrconn_t *peer = http_client_list; peer; peer = peer->next) {
         u_int32_t *channels = channel->direction == RR_BINFRAME_DIR_TX ? peer->tx_channels : peer->rx_channels;
         int count = channel->direction == RR_BINFRAME_DIR_TX ? MAX_TX_CHANNELS : MAX_RX_CHANNELS;

         if (rrserver_client_can_send_binary(peer) && chan_id_in_array(channels, count, id) && media_client_in_channel_room(peer, channel) &&
             peer->media_quality) {
            unsigned hint = rr_media_flow_quality(peer, id, channel->direction, channel->codec, mono_us());

            if (hint < quality) {
               quality = hint;
            }
         }
      }

      fwdsp_set_quality_hint(fwdsp_find_channel_instance(channel->codec, true, channel->uuid), quality);
   }
   dict_free(hint);
}

/* Only server-admin-defined graph cables can expose script PCM to rigs.
 * A script declaration or audio frame is never itself an authorization. */
typedef struct {
   const rrscript_audio_pcm_message_t *packet;
} server_script_pcm_delivery_t;
static void server_script_pcm_to_rig(const char *rig_uuid, void *userdata) {
   const server_script_pcm_delivery_t *delivery = userdata;
   const rrscript_audio_pcm_message_t *p = delivery->packet;
   if (!rig.rigs || !rig_uuid) {
      return;
   }
   rr_server_rig_t *radio = rr_rig_registry_find_uuid(rig.rigs, rig_uuid);
   if (!radio) {
      return;
   }
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   if (!alias || !*alias) {
      return;
   }
   /* Uses the existing generic auxiliary PCM path, not a new transmitter
    * writer. That adapter checks policy, talker state and configured sinks,
    * and never asserts PTT. */
   rrserver_media_audio_script_source(p->id, alias, p->samples, p->frames, p->rate);
}
static void server_script_pcm_port(const rr_event_message_t *message, void *user) {
   (void)user;
   if (!message || !message->payload || message->length != sizeof(rrscript_audio_port_message_t)) {
      return;
   }
   const rrscript_audio_port_message_t *p = message->payload;
   if (!memchr(p->id, 0, sizeof(p->id)) || !g_str_has_prefix(p->id, "rrs.")) {
      return;
   }
   if (!server_script_sources) {
      server_script_sources = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   }
   if (p->action == 'D') {
      /* Retire the actual per-rig mixer sources as well as the catalog
       * handle. Pending buffers cannot leak after script unload/reload. */
      g_mutex_lock(&server_audio_lock);
      if (server_audio_hosts) {
         GHashTableIter it;
         gpointer key, value;
         g_hash_table_iter_init(&it, server_audio_hosts);
         while (g_hash_table_iter_next(&it, &key, &value)) {
            rr_server_audio_host_t *host = value;
            if (host->transport_mix) {
               rr_audio_engine_remove_stream(host->transport_mix, p->id);
            }
            if (host->tx_hq) {
               rr_audio_engine_remove_stream(host->tx_hq, p->id);
            }
         }
      }
      g_mutex_unlock(&server_audio_lock);
      g_hash_table_remove(server_script_sources, p->id);
   } else if (p->action == 'A' && p->direction == 'O' && (p->rate == 16000 || p->rate == 44100 || p->rate == 48000)) {
      g_hash_table_add(server_script_sources, g_strdup(p->id));
   }
}
static void server_script_pcm_restore(const rrscript_audio_port_message_t *p, void *user) {
   (void)user;
   rr_event_message_t message = {.payload = p, .length = sizeof(*p)};
   server_script_pcm_port(&message, NULL);
}
static void server_script_pcm_message(const rr_event_message_t *message, void *user) {
   (void)user;
   if (!message || !message->payload || message->length != sizeof(rrscript_audio_pcm_message_t) || g_atomic_int_get(&server_audio_stopping)) {
      return;
   }
   const rrscript_audio_pcm_message_t *p = message->payload;
   if (!memchr(p->id, 0, sizeof(p->id)) || (p->rate != 16000 && p->rate != 44100 && p->rate != 48000) || p->frames != p->rate / 50 || !server_script_sources ||
       !g_hash_table_contains(server_script_sources, p->id)) {
      return;
   }
   server_script_pcm_delivery_t delivery = {.packet = p};
   rrserver_audio_routing_script_routes(p->id, server_script_pcm_to_rig, &delivery);
}
void rrserver_media_register_events(void) {
   event_on_message_domain_token(RR_SCRIPT_AUDIO_PORT_EVENT, server_script_pcm_port, NULL, "core");
   event_on_message_domain_token(RR_SCRIPT_AUDIO_PCM_EVENT, server_script_pcm_message, NULL, "core");
   rrscript_audio_foreach(server_script_pcm_restore, NULL);
   event_on_binary("media.frame.tx.channel", rrserver_media_talker_frame, NULL);
   event_on("media.subscribed", rrserver_media_subscribed, NULL);
   event_on("media.quality-hint", rrserver_media_quality_hint, NULL);
   event_on("send-media-channels", rrserver_handle_send_media_channels, NULL);
   event_on("remove-media-channel", rrserver_handle_remove_media_channel, NULL);
   event_on("media.codec-select", rrserver_handle_codec_select, NULL);
}
