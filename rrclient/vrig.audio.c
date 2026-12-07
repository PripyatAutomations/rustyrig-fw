// SPDX-License-Identifier: GPL-2.0-only
/* Core-owned PulseAudio module lifecycle. PipeWire's pulse server implements
 * the same module API. No subprocess or shell command is needed. */
#include <glib.h>
#include <librustyaxe/audio.host.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <librustyaxe/core.h>
#include <librustyaxe/event-bus.h>
#include <rrclient/rrclient.h>
#include <rrclient/database.h>
#include <rrclient/sercom.h>
#include <rrclient/vrig.audio.h>
#include <rrclient/vrig.mix.h>
#include <rrclient/audio.h>
#include <librrprotocol/rrprotocol.h>
#include <libfwdspmgr/fwdsp-mgr.h>
#include <unistd.h>

typedef struct {
   uint32_t modules[3];
   bool enabled, pcm_started;
   unsigned channels; /* public virtual device: 1 mono or 2 stereo */
   rr_audio_engine_t *rx_mix;
   int rx_fd;
   rr_audio_host_endpoint_t *native_capture, *native_playback;
   char rx_sources[RR_VRIG_PCM_INPUT_MAX][64];
   char tx_sources[RR_VRIG_PCM_INPUT_MAX][64];
   rr_pcm_stream_format_t tx_formats[RR_VRIG_PCM_INPUT_MAX];
   char rx[64], tx[64], mic[64];
} device_t;
static device_t devices[RR_SERCOM_VRIG_MAX];
static bool vrig_running;
static GSource *timer;
static rr_event_token_t token, rx_token, block_token, destination_token, channels_token;
static GMutex tx_lock;
static rr_vrig_tx_destination_t destinations[RR_SERCOM_VRIG_MAX];
static struct {
   int16_t mono[320];
   gint64 at;
} pending_tx[RR_SERCOM_VRIG_MAX];
static GMutex rx_lock;
static bool stopping;
static gint64 retry_at[RR_SERCOM_VRIG_MAX];
static void reconcile(device_t *d);
unsigned rr_vrig_audio_channels(unsigned slot) {
   return slot < RR_SERCOM_VRIG_MAX ? (devices[slot].channels == 1 ? 1u : 2u) : 0u;
}
bool rr_vrig_audio_enabled(unsigned slot) {
   return slot < RR_SERCOM_VRIG_MAX && devices[slot].enabled;
}
bool rr_vrig_audio_ready(unsigned slot) {
   return slot < RR_SERCOM_VRIG_MAX && devices[slot].enabled && devices[slot].pcm_started;
}
static void channels_received(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(rr_vrig_audio_channels_request_t) || stopping)
      return;
   const rr_vrig_audio_channels_request_t *req=message->payload;
   if (req->slot >= RR_SERCOM_VRIG_MAX || (req->channels != 1 && req->channels != 2) ||
       !rr_vrig_present(req->slot))
      return;
   device_t *d=&devices[req->slot];
   if (d->channels == req->channels) return;
   char key[80];
   g_snprintf(key,sizeof(key),"audio.vrig.%u.channels",req->slot);
   if (!rrclient_database_setting_set(key,req->channels == 1 ? "1" : "2")) {
      Log(LOG_WARN,"vrig.audio","Could not persist vrig%u channel mode",req->slot);
      return;
   }
   /* Only this slot's Pulse resources are rebuilt; routing wires, serial
    * bindings and other rigs remain untouched. */
   const bool was_enabled=d->enabled;
   d->enabled=false;
   reconcile(d);
   d->channels=req->channels;
   d->enabled=was_enabled;
   reconcile(d);
   event_emit("client.audio.route.changed",NULL,NULL);
}
void rr_vrig_audio_set_channels(const rr_vrig_audio_channels_request_t *request) {
   if (request)
      event_emit_message(&(rr_event_message_t){.name=RR_VRIG_AUDIO_CHANNELS_REQUEST,
          .payload=request,.length=sizeof(*request)});
}

static void tx_mix_output(unsigned slot, const int16_t *pcm, size_t frames, void *user) {
   (void)user;
   if (slot >= RR_SERCOM_VRIG_MAX || frames != 320 || !pcm || !g_mutex_trylock(&tx_lock)) {
      return;
   }
   if (destinations[slot].profile[0]) {
      for (size_t i = 0; i < frames; i++) {
         pending_tx[slot].mono[i] = (int16_t)(((int32_t)pcm[i * 2] + pcm[i * 2 + 1]) / 2);
      }
      pending_tx[slot].at = g_get_monotonic_time();
   }
   g_mutex_unlock(&tx_lock);
}
bool rr_vrig_tx_destination(unsigned slot, rr_vrig_tx_destination_t *out) {
   if (slot >= RR_SERCOM_VRIG_MAX || !out) {
      return false;
   }
   g_mutex_lock(&tx_lock);
   *out = destinations[slot];
   g_mutex_unlock(&tx_lock);
   return out->profile[0] && out->rx_uuid[0];
}
static void destination_received(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(rr_vrig_tx_destination_t) || stopping) {
      return;
   }
   const rr_vrig_tx_destination_t *r = message->payload;
   if (r->slot >= RR_SERCOM_VRIG_MAX || !rr_vrig_present(r->slot) || !memchr(r->profile, 0, sizeof(r->profile)) || !memchr(r->rx_uuid, 0, sizeof(r->rx_uuid)) ||
       (!!r->profile[0] != !!r->rx_uuid[0]) || strchr(r->rx_uuid, '|')) {
      return;
   }
   char key[80];
   g_snprintf(key, sizeof(key), "audio.vrig.%u.tx.destination", r->slot);
   char *value = r->profile[0] ? g_strdup_printf("%s|%s", r->profile, r->rx_uuid) : g_strdup("");
   bool ok = rrclient_database_setting_set(key, value);
   g_free(value);
   if (!ok) {
      return;
   }
   audio_vrig_tx_reset(r->slot);
   g_mutex_lock(&tx_lock);
   destinations[r->slot] = *r;
   pending_tx[r->slot].at = 0;
   g_mutex_unlock(&tx_lock);
   event_emit("client.audio.route.changed", NULL, NULL);
}
void rr_vrig_tx_destination_request(const rr_vrig_tx_destination_t *request) {
   if (request) {
      event_emit_message(&(rr_event_message_t){.name = RR_VRIG_TX_DESTINATION, .payload = request, .length = sizeof(*request)});
   }
}
static void capture_pcm(const char *name, const void *pcm, size_t bytes, void *user) {
   (void)name;
   device_t *d = user;
   if (d->pcm_started && pcm && !(bytes % sizeof(int16_t))) {
      rr_vrig_mix_feed((unsigned)(d - devices), "external.tx", pcm, bytes / sizeof(int16_t));
   }
}
static void rx_output(const int16_t *pcm, size_t frames, void *user) {
   device_t *d = user;
   if (!d->native_playback || !pcm) return;
   if (d->channels==2) {
      (void)rr_audio_host_endpoint_submit(d->native_playback, pcm, frames);
   } else {
      /* The internal bus remains stereo even when an app requests mono. */
      int16_t mono[1024];
      for (size_t base=0;base<frames;) {
         size_t count=MIN(frames-base,G_N_ELEMENTS(mono));
         for (size_t i=0;i<count;++i)
            mono[i]=(int16_t)(((int32_t)pcm[2*(base+i)]+pcm[2*(base+i)+1])/2);
         (void)rr_audio_host_endpoint_submit(d->native_playback,mono,count);
         base+=count;
      }
   }
}
size_t rr_vrig_rx_sources(unsigned slot, char (*sources)[64], size_t capacity) {
   if (slot >= RR_SERCOM_VRIG_MAX) {
      return 0;
   }
   size_t n = 0;
   g_mutex_lock(&rx_lock);
   for (unsigned j = 0; j < RR_VRIG_PCM_INPUT_MAX; j++) {
      if (!devices[slot].rx_sources[j][0]) {
         continue;
      }
      if (sources && n < capacity) {
         g_strlcpy(sources[n], devices[slot].rx_sources[j], 64);
      }
      n++;
   }
   g_mutex_unlock(&rx_lock);
   return n;
}
size_t rr_vrig_tx_sources(unsigned slot, char (*sources)[64], size_t capacity) {
   if (slot >= RR_SERCOM_VRIG_MAX) {
      return 0;
   }
   size_t n = 0;
   g_mutex_lock(&rx_lock);
   for (unsigned j = 0; j < RR_VRIG_PCM_INPUT_MAX; j++) {
      if (!devices[slot].tx_sources[j][0]) {
         continue;
      }
      if (sources && n < capacity) {
         g_strlcpy(sources[n], devices[slot].tx_sources[j], 64);
      }
      n++;
   }
   g_mutex_unlock(&rx_lock);
   return n;
}
static int tx_find(device_t *d, const char *source) {
   for (unsigned j = 0; j < RR_VRIG_PCM_INPUT_MAX; j++) {
      if (!strcmp(d->tx_sources[j], source)) {
         return (int)j;
      }
   }
   return -1;
}
static int rx_find(device_t *d, const char *source) {
   for (unsigned j = 0; j < RR_VRIG_PCM_INPUT_MAX; j++) {
      if (!strcmp(d->rx_sources[j], source)) {
         return (int)j;
      }
   }
   return -1;
}
bool rr_vrig_rx_wants(const char *source) {
   if (!source || !*source) {
      return false;
   }
   bool wanted = false;
   g_mutex_lock(&rx_lock);
   for (unsigned i = 0; i < RR_SERCOM_VRIG_MAX; i++) {
      if (rx_find(&devices[i], source) >= 0 || tx_find(&devices[i], source) >= 0) {
         wanted = true;
         break;
      }
   }
   g_mutex_unlock(&rx_lock);
   return wanted;
}
void rr_vrig_rx_feed(const char *source, const void *pcm, size_t frames, const rr_pcm_stream_format_t *format) {
   if (!source || !pcm || !frames || !format || !rr_pcm_stream_format_valid(format)) {
      return;
   }
   g_mutex_lock(&rx_lock);
   for (unsigned i = 0; i < RR_SERCOM_VRIG_MAX; i++) {
      device_t *d = &devices[i];
      int j = tx_find(d, source);
      if (j >= 0) {
         rr_pcm_stream_format_t *old = &d->tx_formats[j];
         if (old->sample_rate_hz != format->sample_rate_hz || old->channels != format->channels || old->format != format->format) {
            rr_vrig_mix_disconnect(i, source);
            memset(old, 0, sizeof(*old));
            if (rr_vrig_mix_connect(i, source, format)) {
               *old = *format;
            }
         }
         if (old->sample_rate_hz) {
            rr_vrig_mix_feed(i, source, pcm, frames);
         }
      }
      if (!d->rx_mix || rx_find(d, source) < 0) {
         continue;
      }
      rr_pcm_stream_format_t old;
      if (!rr_audio_engine_stream_format(d->rx_mix, source, &old) || old.sample_rate_hz != format->sample_rate_hz || old.channels != format->channels ||
          old.format != format->format) {
         rr_audio_engine_remove_stream(d->rx_mix, source);
         if (!rr_audio_engine_add_stream_format(d->rx_mix, source, format) || !rr_audio_engine_route(d->rx_mix, source, 'S')) {
            continue;
         }
      }
      rr_audio_engine_push_pcm(d->rx_mix, source, pcm, frames);
   }
   g_mutex_unlock(&rx_lock);
}
static void rx_route_received(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(rr_vrig_rx_route_t)) {
      return;
   }
   const rr_vrig_rx_route_t *r = message->payload;
   if (r->slot >= RR_SERCOM_VRIG_MAX || !memchr(r->source, 0, sizeof(r->source)) || !r->source[0] || !strcmp(r->source, "rig.src")) {
      return;
   }
   if (r->connect && !rr_vrig_present(r->slot)) {
      return;
   }
   device_t *d = &devices[r->slot];
   g_mutex_lock(&rx_lock);
   if (!strcmp(r->source, "external.tx")) {
      g_mutex_unlock(&rx_lock);
      return;
   }
   int j = r->tx ? tx_find(d, r->source) : rx_find(d, r->source);
   if ((r->connect && j >= 0) || (!r->connect && j < 0)) {
      g_mutex_unlock(&rx_lock);
      return;
   }
   if (r->connect) {
      j = r->tx ? tx_find(d, "") : rx_find(d, "");
   }
   if (j < 0) {
      g_mutex_unlock(&rx_lock);
      return;
   }
   char key[80];
   snprintf(key, sizeof(key), "audio.vrig.%u.%s.source.%d", r->slot, r->tx ? "tx" : "rx", j);
   bool ok = rrclient_database_setting_set(key, r->connect ? r->source : "");
   if (ok) {
      if (r->tx) {
         if (!r->connect) {
            rr_vrig_mix_disconnect(r->slot, r->source);
         }
         memset(&d->tx_formats[j], 0, sizeof(d->tx_formats[j]));
         g_strlcpy(d->tx_sources[j], r->connect ? r->source : "", 64);
      } else {
         if (!r->connect && d->rx_mix) {
            rr_audio_engine_remove_stream(d->rx_mix, r->source);
         }
         g_strlcpy(d->rx_sources[j], r->connect ? r->source : "", 64);
      }
   }
   g_mutex_unlock(&rx_lock);
   if (ok) {
      event_emit("client.audio.route.changed", NULL, NULL);
   }
}
void rr_vrig_rx_request(const rr_vrig_rx_route_t *req) {
   if (req) {
      event_emit_message(&(rr_event_message_t){.name = RR_VRIG_RX_ROUTE, .payload = req, .length = sizeof(*req)});
   }
}
static void pcm_stop(device_t *d) {
   unsigned slot = (unsigned)(d - devices);
   char name[64];
   snprintf(name, sizeof(name), "src.vrig%u", slot);
   d->pcm_started = false;
   fwdsp_processor_stop(name);
   g_mutex_lock(&rx_lock);
   rr_vrig_mix_disconnect(slot, "external.tx");
   rr_audio_engine_free(d->rx_mix);
   d->rx_mix = NULL;
   if (d->rx_fd >= 0) {
      close(d->rx_fd);
      d->rx_fd = -1;
   }
   g_mutex_unlock(&rx_lock);
   snprintf(name, sizeof(name), "sink.vrig%u", slot);
   fwdsp_processor_stop(name);
   rr_audio_host_endpoint_close(d->native_capture);
   rr_audio_host_endpoint_close(d->native_playback);
   d->native_capture = d->native_playback = NULL;
}
static bool pcm_start(device_t *d) {
   if (d->pcm_started) {
      return true;
   }
   const unsigned slot = (unsigned)(d - devices);
   const rr_pcm_stream_format_t narrow = {16000, 1, RR_PCM_S16LE};
   const rr_audio_host_pcm_format_t input = {.sample_rate = 16000, .channels = d->channels};
   const rr_audio_host_pcm_format_t output = {.sample_rate = 48000, .channels = d->channels};
   if (!rr_audio_host_available("pulse") || !rr_vrig_mix_open(slot, tx_mix_output, NULL) || !rr_vrig_mix_connect(slot, "external.tx", &narrow)) {
      pcm_stop(d);
      return false;
   }
   char source[128];
   g_snprintf(source, sizeof(source), "%s.monitor", d->tx);
   char dsp_name[32];
   g_snprintf(dsp_name, sizeof(dsp_name), "rrclient-vrig%u", slot);
   d->native_capture = rr_audio_host_endpoint_new_named("pulse", source, RR_AUDIO_HOST_CAPTURE, &input, dsp_name);
   d->native_playback = rr_audio_host_endpoint_new_named("pulse", d->rx, RR_AUDIO_HOST_PLAYBACK, &output, dsp_name);
   g_mutex_lock(&rx_lock);
   d->rx_mix = rr_audio_engine_new_rate(48000, rx_output, d);
   bool ok = d->native_capture && d->native_playback && d->rx_mix && rr_audio_engine_start(d->rx_mix);
   g_mutex_unlock(&rx_lock);
   if (!ok) {
      pcm_stop(d);
      return false;
   }
   d->pcm_started = true;
   return true;
}
static void native_vrig_capture(const int16_t *pcm, size_t frames, void *user) {
   device_t *d=user;
   if (!pcm || !d) return;
   if (d->channels==1) {
      capture_pcm(NULL,pcm,frames*sizeof(*pcm),user);
   } else {
      /* External app's full-duplex stereo TX is mixed into the existing
       * narrowband 16 kHz radio TX input, preserving the public 2ch card. */
      int16_t mono[1024];
      for (size_t base=0;base<frames;) {
         size_t count=MIN(frames-base,G_N_ELEMENTS(mono));
         for (size_t i=0;i<count;++i)
            mono[i]=(int16_t)(((int32_t)pcm[2*(base+i)]+pcm[2*(base+i)+1])/2);
         capture_pcm(NULL,mono,count*sizeof(*mono),user);
         base+=count;
      }
   }
}

static void publish(device_t *d, bool success) {
   rr_vrig_audio_result_t result = {.request = {.slot = (unsigned)(d - devices), .enabled = d->enabled}, .success = success};
   event_emit_message(&(rr_event_message_t){.name = RR_VRIG_AUDIO_RESULT, .payload = &result, .length = sizeof(result)});
}
/* Device ownership lives in the optional Pulse module, never in the
 * client executable. Operations are bounded there; PCM transport remains
 * in the existing fwdsp / audio graph. */
static void reconcile(device_t *d) {
   if (!d) {
      return;
   }
   if (!d->enabled || stopping) {
      if (d->pcm_started) {
         pcm_stop(d);
      }
      for (int i = 2; i >= 0; i--) {
         if (d->modules[i] == UINT32_MAX) {
            continue;
         }
         if (rr_audio_host_unload_virtual("pulse", d->modules[i])) {
            d->modules[i] = UINT32_MAX;
         } else {
            Log(LOG_WARN, "vrig.audio", "Unable to unload Pulse virtual module for slot %u", (unsigned)(d - devices));
         }
      }
      return;
   }
   if (!rr_audio_host_available("pulse")) {
      return;
   }
   const unsigned slot = (unsigned)(d - devices);
   if (g_get_monotonic_time() < retry_at[slot]) {
      return;
   }
   for (unsigned i = 0; i < 3; i++) {
      if (d->modules[i] != UINT32_MAX) {
         continue;
      }
      char args[512];
      const char *module = NULL;
      if (i < 2) {
         module = "module-null-sink";
         snprintf(args, sizeof(args),
                  "sink_name=%s rate=48000 channels=%u channel_map=%s sink_properties=device.description=rrclient-vrig%u-%s",
                  i ? d->tx : d->rx, d->channels, d->channels == 1 ? "mono" : "front-left,front-right", (unsigned)(d - devices), i ? "TX" : "RX_internal");
      } else {
         module = "module-remap-source";
         snprintf(args, sizeof(args), "master=%s.monitor source_name=%s source_properties=device.description=rrclient-vrig%u-RX", d->rx, d->mic,
                  (unsigned)(d - devices));
      }
      uint32_t index = UINT32_MAX;
      if (!rr_audio_host_load_virtual("pulse", module, args, &index)) {
         Log(LOG_WARN, "vrig.audio", "vrig%u: Pulse virtual audio module %s creation failed; retrying", slot, module);
         /* Roll back partial resources without losing the user's persisted
          * export choice. A transient Pulse failure must not disable a rig
          * permanently or require manually toggling its checkbox. */
         d->enabled = false;
         reconcile(d);
         d->enabled = true;
         retry_at[slot] = g_get_monotonic_time() + 5000000;
         publish(d, false);
         return;
      }
      d->modules[i] = index;
   }
   if (!d->pcm_started) {
      bool ok = pcm_start(d);
      if (!ok) {
         Log(LOG_WARN, "vrig.audio", "vrig%u: native PCM startup failed; retrying virtual audio export", slot);
         d->enabled = false;
         reconcile(d);
         d->enabled = true;
         retry_at[slot] = g_get_monotonic_time() + 5000000;
      }
      publish(d, ok);
   }
}
static gboolean poll_pulse(gpointer unused) {
   (void)unused;
   for (unsigned i = 0; i < RR_SERCOM_VRIG_MAX; i++) {
      device_t *d = &devices[i];
      int16_t mono[320];
      g_mutex_lock(&tx_lock);
      gint64 at = pending_tx[i].at;
      if (at) {
         memcpy(mono, pending_tx[i].mono, sizeof(mono));
      }
      pending_tx[i].at = 0;
      g_mutex_unlock(&tx_lock);
      bool fresh = at && g_get_monotonic_time() - at <= 40000;
      audio_vrig_tx_tick(i, fresh ? mono : NULL, fresh ? G_N_ELEMENTS(mono) : 0);
      if (d->pcm_started && d->native_capture) {
         rr_audio_host_endpoint_drain(d->native_capture, native_vrig_capture, d, 8);
      }
      if ((d->enabled && !d->pcm_started) || (!d->enabled && (d->modules[0] != UINT32_MAX || d->modules[1] != UINT32_MAX || d->modules[2] != UINT32_MAX))) {
         reconcile(d);
      }
   }
   return G_SOURCE_CONTINUE;
}
static void request_received(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(rr_vrig_audio_request_t)) {
      return;
   }
   const rr_vrig_audio_request_t *req = message->payload;
   if (req->slot >= RR_SERCOM_VRIG_MAX || stopping || (req->enabled && !rr_vrig_present(req->slot))) {
      return;
   }
   device_t *d = &devices[req->slot];
   char key[80];
   snprintf(key, sizeof(key), "audio.vrig.%u.export", req->slot);
   if (!rrclient_database_setting_set(key, req->enabled ? "true" : "false")) {
      publish(d, false);
      return;
   }
   d->enabled = req->enabled;
   reconcile(d);
   if (!d->enabled && d->modules[0] == UINT32_MAX) {
      publish(d, true);
   }
}
void rr_vrig_audio_request(const rr_vrig_audio_request_t *req) {
   if (req) {
      event_emit_message(&(rr_event_message_t){.name = RR_VRIG_AUDIO_REQUEST, .payload = req, .length = sizeof(*req)});
   }
}
static void block_received(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(rr_vrig_block_request_t) || stopping) {
      return;
   }
   const rr_vrig_block_request_t *req = message->payload;
   unsigned slot = req->slot;
   if (req->create && slot == RR_SERCOM_VRIG_MAX) {
      for (slot = 0; slot < RR_SERCOM_VRIG_MAX; slot++) {
         if (!rr_vrig_present(slot) && devices[slot].modules[0] == UINT32_MAX && devices[slot].modules[1] == UINT32_MAX &&
             devices[slot].modules[2] == UINT32_MAX) {
            break;
         }
      }
   }
   if (slot >= RR_SERCOM_VRIG_MAX) {
      return;
   }
   device_t *d = &devices[slot];
   char key[96];
   g_snprintf(key, sizeof(key), "routing.vrig.%u.present", slot);
   if (req->create) {
      if (rr_vrig_present(slot) || d->modules[0] != UINT32_MAX || d->modules[1] != UINT32_MAX || d->modules[2] != UINT32_MAX) {
         return;
      }
      if (!rr_vrig_mix_open(slot, tx_mix_output, NULL)) {
         return;
      }
      if (!rrclient_database_setting_set(key, "true")) {
         rr_vrig_mix_close(slot);
         return;
      }
      /* Virtual audio is enabled when a block is created. The existing
       * Export sound device action can explicitly turn it off. */
      g_snprintf(key, sizeof(key), "audio.vrig.%u.export", slot);
      if (!rrclient_database_setting_set(key, "true")) {
         Log(LOG_WARN, "vrig.audio", "Could not persist vrig%u sound export", slot);
      }
      char channel_key[80];
      g_snprintf(channel_key,sizeof(channel_key),"audio.vrig.%u.channels",slot);
      if (!rrclient_database_setting_set(channel_key,"2")) {
         Log(LOG_WARN,"vrig.audio","Could not persist vrig%u default stereo mode",slot);
      }
      d->channels=2;
      d->enabled = true;
      if (!rr_sercom_vrig_ensure_ports(slot))
         Log(LOG_WARN, "vrig.audio", "vrig%u created but CAT/GPS PTY export is incomplete", slot);
      reconcile(d);
   } else {
      if (!rr_vrig_present(slot)) {
         return;
      }
      /* Tombstone first: a failure during cleanup must not restore an old
       * wire or export on the next launch. */
      if (!rrclient_database_setting_set(key, "false")) {
         return;
      }
      audio_vrig_tx_reset(slot);
      g_mutex_lock(&tx_lock);
      memset(&destinations[slot], 0, sizeof(destinations[slot]));
      pending_tx[slot].at = 0;
      g_mutex_unlock(&tx_lock);
      d->enabled = false;
      if (d->pcm_started) {
         pcm_stop(d);
      }
      reconcile(d);
      bool ok = rr_sercom_vrig_remove(slot);
      g_snprintf(key, sizeof(key), "audio.vrig.%u.tx.destination", slot);
      if (!rrclient_database_setting_set(key, "")) {
         ok = false;
      }
      g_snprintf(key, sizeof(key), "audio.vrig.%u.channels", slot);
      if (!rrclient_database_setting_set(key, "")) ok=false;
      g_snprintf(key, sizeof(key), "audio.vrig.%u.export", slot);
      if (!rrclient_database_setting_set(key, "false")) {
         ok = false;
      }
      g_snprintf(key, sizeof(key), "audio.vrig.%u.rx.source", slot);
      if (!rrclient_database_setting_set(key, "")) {
         ok = false;
      }
      g_mutex_lock(&rx_lock);
      for (unsigned j = 0; j < RR_VRIG_PCM_INPUT_MAX; j++) {
         for (unsigned tx = 0; tx < 2; tx++) {
            g_snprintf(key, sizeof(key), "audio.vrig.%u.%s.source.%u", slot, tx ? "tx" : "rx", j);
            if (!rrclient_database_setting_set(key, "")) {
               ok = false;
            }
         }
      }
      memset(d->rx_sources, 0, sizeof(d->rx_sources));
      memset(d->tx_sources, 0, sizeof(d->tx_sources));
      memset(d->tx_formats, 0, sizeof(d->tx_formats));
      rr_vrig_mix_close(slot);
      g_mutex_unlock(&rx_lock);
      if (!ok) {
         Log(LOG_WARN, "vrig.audio", "Virtual rig %u removed; some saved settings could not be cleared", slot);
      }
   }
   event_emit("client.audio.route.changed", NULL, NULL);
}
void rr_vrig_audio_init(void) {
   if (vrig_running) {
      return;
   }
   vrig_running = true;
   stopping = false;
   memset(retry_at, 0, sizeof(retry_at));
   for (unsigned i = 0; i < RR_SERCOM_VRIG_MAX; i++) {
      device_t *d = &devices[i];
      *d = (device_t){.modules = {UINT32_MAX, UINT32_MAX, UINT32_MAX}, .rx_fd = -1, .channels = 2};
      char channel_key[80];
      g_snprintf(channel_key,sizeof(channel_key),"audio.vrig.%u.channels",i);
      char *channel_value=rrclient_database_setting_get(channel_key);
      if (channel_value && !strcmp(channel_value,"1")) d->channels=1;
      g_free(channel_value);
      /* Public virtual sound endpoints are distinct from native host
       * DSP streams; ALSA Pulse-plugin aliases share the same vrig index. */
      snprintf(d->rx, sizeof(d->rx), "rrclient-vrig%u-rx-internal", i);
      snprintf(d->tx, sizeof(d->tx), "rrclient-vrig%u-tx", i);
      snprintf(d->mic, sizeof(d->mic), "rrclient-vrig%u-rx", i);
      if (!rr_vrig_present(i)) {
         continue;
      }
      char key[80];
      snprintf(key, sizeof(key), "audio.vrig.%u.tx.destination", i);
      char *target = rrclient_database_setting_get(key);
      char *sep = target ? strrchr(target, '|') : NULL;
      if (sep && sep != target && sep[1] && (size_t)(sep - target) < sizeof(destinations[i].profile) && strlen(sep + 1) < sizeof(destinations[i].rx_uuid)) {
         *sep = 0;
         g_mutex_lock(&tx_lock);
         destinations[i].slot = i;
         g_strlcpy(destinations[i].profile, target, sizeof(destinations[i].profile));
         g_strlcpy(destinations[i].rx_uuid, sep + 1, sizeof(destinations[i].rx_uuid));
         g_mutex_unlock(&tx_lock);
      }
      g_free(target);
      snprintf(key, sizeof(key), "audio.vrig.%u.export", i);
      char *saved = rrclient_database_setting_get(key);
      d->enabled = !saved || !strcmp(saved, "true");
      g_free(saved);
      for (unsigned j = 0; j < RR_VRIG_PCM_INPUT_MAX; j++) {
         snprintf(key, sizeof(key), "audio.vrig.%u.rx.source.%u", i, j);
         saved = rrclient_database_setting_get(key);
         if (!saved && j == 0) {
            snprintf(key, sizeof(key), "audio.vrig.%u.rx.source", i);
            saved = rrclient_database_setting_get(key);
         }
         if (saved && *saved && strlen(saved) < 64 && strcmp(saved, "rig.src") && rx_find(d, saved) < 0) {
            g_strlcpy(d->rx_sources[j], saved, 64);
         }
         g_free(saved);
         snprintf(key, sizeof(key), "audio.vrig.%u.tx.source.%u", i, j);
         saved = rrclient_database_setting_get(key);
         if (saved && *saved && strlen(saved) < 64 && strcmp(saved, "rig.src") && strcmp(saved, "external.tx") && tx_find(d, saved) < 0) {
            g_strlcpy(d->tx_sources[j], saved, 64);
         }
         g_free(saved);
      }
      if (!rr_vrig_mix_open(i, tx_mix_output, NULL)) {
         Log(LOG_WARN, "vrig.audio", "Unable to open virtual rig %u TX mixer", i);
      }
   }
   token = event_on_message_domain_token(RR_VRIG_AUDIO_REQUEST, request_received, NULL, "core");
   channels_token=event_on_message_domain_token(RR_VRIG_AUDIO_CHANNELS_REQUEST,channels_received,NULL,"core");
   rx_token = event_on_message_domain_token(RR_VRIG_RX_ROUTE, rx_route_received, NULL, "core");
   block_token = event_on_message_domain_token(RR_VRIG_BLOCK_REQUEST, block_received, NULL, "core");
   destination_token = event_on_message_domain_token(RR_VRIG_TX_DESTINATION, destination_received, NULL, "core");
   timer = g_timeout_source_new(20);
   g_source_set_callback(timer, poll_pulse, NULL, NULL);
   g_source_attach(timer, rrclient_core_context());
}
void rr_vrig_audio_shutdown(void) {
   if (!vrig_running) {
      return;
   }
   stopping = true;
   if (token) {
      event_off_token(token);
      token = 0;
   }
   if (channels_token) {event_off_token(channels_token); channels_token=0;}
   if (rx_token) {
      event_off_token(rx_token);
      rx_token = 0;
   }
   if (block_token) {
      event_off_token(block_token);
      block_token = 0;
   }
   if (destination_token) {
      event_off_token(destination_token);
      destination_token = 0;
   }
   for (unsigned i = 0; i < RR_SERCOM_VRIG_MAX; i++) {
      audio_vrig_tx_reset(i);
   }
   g_mutex_lock(&tx_lock);
   memset(destinations, 0, sizeof(destinations));
   memset(pending_tx, 0, sizeof(pending_tx));
   g_mutex_unlock(&tx_lock);
   if (timer) {
      g_source_destroy(timer);
      g_source_unref(timer);
      timer = NULL;
   }
   for (unsigned i = 0; i < RR_SERCOM_VRIG_MAX; i++) {
      devices[i].enabled = false;
      reconcile(&devices[i]);
   }
   vrig_running = false;
}
