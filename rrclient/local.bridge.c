//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
/* Local SDR host: reuse the rrbridge process and Kiwi driver, no rrserver. All control and resampler callbacks are owned by the client main context. */
#ifndef RR_LIBEXECDIR
#define RR_LIBEXECDIR "/usr/libexec/rustyrig"
#endif
#include <rrclient/local.bridge.h>
#include <rrclient/rrclient.h>
#include <rrclient/database.h>
#include <librrprotocol/rig.command.h>
#include <rrclient/rooms.h>
#include <librrprotocol/rrprotocol.h>
#include <rrclient/ui.h>
#include <rrclient/audio.h>
#include <rrclient/media.h>
#include <rrclient/receiver.directory.h>
#include <rrclient/sercom.h>
#include <time.h>
#include <math.h>
#include <librrprotocol/ws.serial.h>
#include <librustyaxe/maidenhead.h>
#include <librrprotocol/bridge.ipc.h>
#include <librrprotocol/bridge.media.h>
#include <librrprotocol/bridge.iq.h>
#include <rrbridge/iq.dsp.h>
#include <rrbridge/spectrum.row.h>
#include <libfwdspmgr/fwdsp-mgr.h>
#include <librustyaxe/core.h>
#include <librustyaxe/scheduler.h>
#include <librustyaxe/event-bus.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <librustyaxe/subproc.h>
#include <signal.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

typedef struct bridge_instance {
   int control, media, spectrum, iq_fd, diagnostic_fd;
   rr_bridge_iq_dsp_t iq_dsp;
   uint64_t iq_frames, iq_bad;
   size_t diagnostic_len;
   char diagnostic[1024];
   char startup_error[256]; /* Latest child stderr line for actionable failures. */
   pid_t pid;
   subproc_t process;
   guint timer, kill_timer;
   char *url, *config;
   char driver[32];
   char stream[64], hq_stream[64], resampler[64];
   unsigned slot;
   bool online, pcm_started, ever_online, audio_ready, hq_ready, stopping;
   uint32_t hq_rate; /* actual native source rate, 44100 or 48000 */
   bool approximate_location;
   int32_t latitude_e7, longitude_e7;
   char location_grid[11];
   gint64 gps_last_emit, connect_started_us;
   unsigned rate;
   gint64 resampler_retry_at, audio_retry_at, iq_report_at, iq_info_at;
   bool iq_demod_warning_reported;
   uint64_t iq_pcm_frames, iq_audio_failures;
   uint64_t rx_pcm_frames, legacy_mix_queued, legacy_mix_skipped;
   uint64_t rx_pcm_samples, legacy_mix_skipped_samples;
   gint64 rx_pcm_report_at;
   uint64_t pending, serial, frequency_hz, pending_hz;
   uint64_t traffic_rx, traffic_tx;
   uint64_t rf_rows_received, rf_rows_published;
   bool rf_stalled;
   gint64 rf_report_at, rf_ui_last_emit;
   rr_local_bridge_stats_t stats;
   char pending_mode[16];
   bool queued_tune;
   uint64_t queued_hz;
   char queued_mode[16];
   char mode[16];
   char connection_error[256]; /* Latest upstream rejection for UI feedback. */
   rrp_bridge_ipc_message_t caps;
} bridge_instance;

static bridge_instance *bridges[26];
static rrclient_local_bridge_iq_frame_fn iq_receiver;
static void *iq_receiver_user;
void rrclient_local_bridge_set_iq_receiver(rrclient_local_bridge_iq_frame_fn fn,
                                           void *user) {
   /* The bridge poll and graph executor both live on the client core
    * context. The owner must unregister before destroying its userdata. */
   iq_receiver = fn;
   iq_receiver_user = fn ? user : NULL;
}
/* Retain a Kiwi receiver's live settings for reconnection within this client
 * session. This is deliberately NOT a per-receiver persistent database:
 * new receivers still use the single plugin-wide last-frequency preference. */
typedef struct {
   uint64_t hz;
   char mode[16];
   GHashTable *controls; /* name -> value; replayed after new child is online */
} kiwi_session_settings_t;
static GHashTable *kiwi_session_settings;
static void kiwi_settings_free(gpointer data) {
   kiwi_session_settings_t *settings = data;
   if (settings->controls) {
      g_hash_table_destroy(settings->controls);
   }
   g_free(settings);
}
static kiwi_session_settings_t *kiwi_settings_for(const char *url, gboolean create) {
   if (!url || !*url) {
      return NULL;
   }
   if (!kiwi_session_settings) {
      if (!create) {
         return NULL;
      }
      kiwi_session_settings = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, kiwi_settings_free);
   }
   kiwi_session_settings_t *settings = g_hash_table_lookup(kiwi_session_settings, url);
   if (!settings && create) {
      settings = g_new0(kiwi_session_settings_t, 1);
      settings->controls = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
      g_hash_table_insert(kiwi_session_settings, g_strdup(url), settings);
   }
   return settings;
}
static void kiwi_settings_capture(const bridge_instance *b) {
   if (!b || !b->url || strcmp(b->driver, "kiwi") || !b->frequency_hz || !*b->mode) {
      return;
   }
   kiwi_session_settings_t *settings = kiwi_settings_for(b->url, TRUE);
   settings->hz = b->frequency_hz;
   g_strlcpy(settings->mode, b->mode, sizeof(settings->mode));
}
static void kiwi_settings_restore_controls(bridge_instance *b) {
   if (!b || !b->url || strcmp(b->driver, "kiwi") || b->control < 0) {
      return;
   }
   kiwi_session_settings_t *settings = kiwi_settings_for(b->url, FALSE);
   if (!settings || !settings->controls) {
      return;
   }
   GHashTableIter iter;
   gpointer key, value;
   g_hash_table_iter_init(&iter, settings->controls);
   while (g_hash_table_iter_next(&iter, &key, &value)) {
      rrp_bridge_ipc_message_t cmd;
      rrp_bridge_ipc_init(&cmd, RRP_BRIDGE_IPC_CONTROL);
      g_strlcpy(cmd.name, "local", sizeof(cmd.name));
      g_strlcpy(cmd.driver, b->driver, sizeof(cmd.driver));
      g_strlcpy(cmd.metadata_key, key, sizeof(cmd.metadata_key));
      g_strlcpy(cmd.metadata_value, value, sizeof(cmd.metadata_value));
      if (!rrp_bridge_ipc_send(b->control, &cmd)) {
         Log(LOG_WARN, "local.bridge", "%s: failed restoring Kiwi control %s", b->stream, (const char *)key);
      }
   }
}

/* One persistent frequency per plugin, never per receiver URL or slot. */
#define KIWI_LAST_FREQUENCY_KEY "sdr.plugin.kiwi.last_frequency_hz"
#define KIWI_LAST_MODE_KEY "sdr.plugin.kiwi.last_mode"
static const char *kiwi_valid_mode(const char *mode) {
   static const char *modes[] = {"USB", "USN", "LSB", "LSN", "AM", "AMN", "AMW", "SAM", "SAL", "SAU", "SAS", "QAM", "CW", "CWN", "NBFM", "NNFM", "IQ"};
   for (size_t i = 0; mode && i < G_N_ELEMENTS(modes); i++) {
      if (!g_ascii_strcasecmp(mode, modes[i])) {
         return modes[i];
      }
   }
   return NULL;
}
static const char *bridge_plugin_initial_mode(const char *driver) {
   if (!strcmp(driver, "ubersdr")) {
      return "USB";
   }
   if (!strcmp(driver, "novasdr")) {
      return ""; /* Adopt receiver's advertised demodulation mode on startup. */
   }
   if (!strcmp(driver, "fmdx")) {
      return "WFM";
   }
   if (!strcmp(driver, "rtl_tcp")) {
      return "NFM";
   }
   if (!strcmp(driver, "spyserver")) {
      return "USB";
   }
   if (strcmp(driver, "kiwi")) {
      return "USB";
   }
   char *saved = rrclient_database_setting_get(KIWI_LAST_MODE_KEY);
   const char *mode = kiwi_valid_mode(saved);
   g_free(saved);
   return mode ? mode : "USB";
}
#define KIWI_FIRST_FREQUENCY_HZ UINT64_C(7100000)
static uint64_t bridge_plugin_initial_frequency(const char *driver) {
   if (!g_strcmp0(driver, "ubersdr")) {
      return UINT64_C(7100000);
   }
   if (!g_strcmp0(driver, "novasdr")) {
      return 0; /* Receiver advertises its own initial frequency. */
   }
   if (!g_strcmp0(driver, "fmdx")) {
      return UINT64_C(100000000);
   }
   if (!g_strcmp0(driver, "rtl_tcp")) {
      return UINT64_C(100000000);
   }
   if (!g_strcmp0(driver, "spyserver")) {
      return UINT64_C(7100000);
   }
   if (g_strcmp0(driver, "kiwi")) {
      return KIWI_FIRST_FREQUENCY_HZ;
   }
   char *saved = rrclient_database_setting_get(KIWI_LAST_FREQUENCY_KEY);
   uint64_t hz = KIWI_FIRST_FREQUENCY_HZ;
   if (saved && *saved) {
      char *end = NULL;
      errno = 0;
      guint64 parsed = g_ascii_strtoull(saved, &end, 10);
      if (!errno && end != saved && !*end && parsed >= 1000 && parsed <= 30000000) {
         hz = parsed;
      }
   }
   g_free(saved);
   return hz;
}
size_t rrclient_local_bridge_stats_snapshot(rr_local_bridge_stats_t *out, size_t capacity) {
   size_t count = 0;

   for (size_t i = 0; i < G_N_ELEMENTS(bridges); i++) {
      const bridge_instance *b = bridges[i];

      if (!b || b->pid <= 0) {
         continue;
      }

      if (out && count < capacity) {
         out[count] = b->stats;
         g_strlcpy(out[count].id, b->stream, sizeof(out[count].id));
         g_strlcpy(out[count].driver, b->driver, sizeof(out[count].driver));
         out[count].pid = (int)b->pid;
      }
      count++;
   }

   return count;
}

static void local_bridge_stats_update(bridge_instance *b, const char *value) {
   unsigned long long in = 0, out = 0, bytes = 0, frames = 0, errors = 0;
   int n = 0;

   if (sscanf(value, "v1 in=%llu out=%llu pcm_bytes=%llu pcm_frames=%llu errors=%llu%n", &in, &out, &bytes, &frames, &errors, &n) != 5 || n <= 0 ||
       value[n] != '\0') {
      return;
   }
   b->stats.ipc_in = (uint64_t)in;
   b->stats.ipc_out = (uint64_t)out;
   b->stats.pcm_bytes = (uint64_t)bytes;
   b->stats.pcm_frames = (uint64_t)frames;
   b->stats.errors = (uint64_t)errors;
   b->stats.last_report_us = (uint64_t)g_get_monotonic_time();
}

/* Core writes, GTK reads a snapshot. Keep totals monotonic across child restarts/disconnects; a subprocess's counters start at zero each time. */
static GMutex kiwi_traffic_lock;
static uint64_t kiwi_traffic_rx, kiwi_traffic_tx;
void rrclient_local_bridge_traffic(uint64_t *rx, uint64_t *tx) {
   g_mutex_lock(&kiwi_traffic_lock);

   if (rx) {
      *rx = kiwi_traffic_rx;
   }

   if (tx) {
      *tx = kiwi_traffic_tx;
   }
   g_mutex_unlock(&kiwi_traffic_lock);
}

static void bridge_traffic_update(bridge_instance *b, const char *key, const char *value) {
   if (!b || g_strcmp0(b->driver, "kiwi") || !value || !*value) {
      return;
   }
   char *end = NULL;
   uint64_t count = g_ascii_strtoull(value, &end, 10);

   if (!end || end == value || *end) {
      return;
   }
   uint64_t *last = NULL, *total = NULL;

   if (!strcmp(key, "traffic.rx")) {
      last = &b->traffic_rx;
      total = &kiwi_traffic_rx;
   } else if (!strcmp(key, "traffic.tx")) {
      last = &b->traffic_tx;
      total = &kiwi_traffic_tx;
   } else {
      return;
   }
   g_mutex_lock(&kiwi_traffic_lock);
   /* A counter reset is possible after a driver retry; don't subtract it. */
   uint64_t delta = count >= *last ? count - *last : count;
   *total += delta;
   *last = count;
   g_mutex_unlock(&kiwi_traffic_lock);
}

/* Core publishes a value-only view. GTK never dereferences bridge instances. */
static GMutex bridge_ui_lock;
static rr_local_bridge_ui_state_t bridge_ui;
static rr_local_bridge_ui_state_t bridge_ui_vfos[26];
static char bridge_ui_urls[26][1024];
static bool bridge_ui_urls_live[26];
static bool bridge_ui_urls_connecting[26];
static bool bridge_ui_urls_reconnecting[26];
/* Cooldown is keyed by the canonical receiver URL, independent of the
 * worker slot. GTK only reads copies under the published-state mutex.
 * A single driver invocation makes its own bounded reconnect attempts before
 * declaring terminal failure; do not penalize individual transient retries. */
#define RR_SDR_UNREACHABLE_US (G_GINT64_CONSTANT(3600) * G_USEC_PER_SEC)
static GHashTable *bridge_failed_urls; /* URL -> gint64* monotonic expiry */
static void bridge_failure_set(const char *url, bool failed) {
   if (!url || !*url) return;
   g_mutex_lock(&bridge_ui_lock);
   if (failed) {
      if (!bridge_failed_urls)
         bridge_failed_urls=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);
      gint64 *expiry=g_new(gint64,1);
      *expiry=g_get_monotonic_time()+RR_SDR_UNREACHABLE_US;
      g_hash_table_replace(bridge_failed_urls,g_strdup(url),expiry);
   } else if (bridge_failed_urls) {
      g_hash_table_remove(bridge_failed_urls,url);
   }
   g_mutex_unlock(&bridge_ui_lock);
}
gint64 rrclient_local_bridge_ui_unreachable_until(const char *url) {
   if (!url || !*url) return 0;
   gint64 expiry=0;
   g_mutex_lock(&bridge_ui_lock);
   gint64 *value=bridge_failed_urls ? g_hash_table_lookup(bridge_failed_urls,url) : NULL;
   if (value && *value>g_get_monotonic_time()) expiry=*value;
   g_mutex_unlock(&bridge_ui_lock);
   return expiry;
}
bool rrclient_local_bridge_ui_failed(const char *url) {
   return rrclient_local_bridge_ui_unreachable_until(url)!=0;
}
/* Called by the Directory's low-frequency GUI refresh to retire cooldowns.
 * The authoritative state remains keyed to URL and never lives in a row. */
bool rrclient_local_bridge_ui_expire_failures(void) {
   bool changed=false;
   g_mutex_lock(&bridge_ui_lock);
   if (bridge_failed_urls) {
      GHashTableIter iter;
      gpointer key,value;
      gint64 now=g_get_monotonic_time();
      g_hash_table_iter_init(&iter,bridge_failed_urls);
      while (g_hash_table_iter_next(&iter,&key,&value)) {
         if (*(gint64 *)value<=now) {
            g_hash_table_iter_remove(&iter);
            changed=true;
         }
      }
   }
   g_mutex_unlock(&bridge_ui_lock);
   return changed;
}
static void bridge_terminal_failure(bridge_instance *b,const char *reason) {
   if (!b || b->stopping) return;
   Log(LOG_WARN,"local.bridge.lifecycle",
       "%s driver=%s FAILED url=%s: %s; clearing pending/Connected SDRs",
       b->stream,b->driver,b->url?b->url:"(unknown)",reason?reason:"connection retries exhausted");
   bridge_failure_set(b->url,true);
   Log(LOG_WARN,"local.bridge.lifecycle",
       "%s unreachable for 3600 seconds; retry permitted after cooldown expires",
       b->url?b->url:"(unknown)");
}


static void bridge_publish_ui(void) {
   rr_local_bridge_ui_state_t state = {0};
   state.vfo = rrclient_room_active_vfo("&local-sdr");
   unsigned slot = (unsigned)(state.vfo - 'A');
   bridge_instance *active = slot < G_N_ELEMENTS(bridges) ? bridges[slot] : NULL;

   if (active && active->online && active->pid > 0) {
      state.connected = true;
      state.frequency_hz = active->frequency_hz;
      g_strlcpy(state.mode, active->mode, sizeof(state.mode));
      g_strlcpy(state.rx_modes, active->caps.rx_modes, sizeof(state.rx_modes));
      state.waterfall = (active->caps.flags & RRP_BRIDGE_WATERFALL) != 0;
      state.min_zoom = active->caps.waterfall_zoom_min;
      state.max_zoom = active->caps.waterfall_zoom_max;
   }
   g_mutex_lock(&bridge_ui_lock);
   bridge_ui = state;

   for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
      bridge_instance *b = bridges[i];
      rr_local_bridge_ui_state_t *view = &bridge_ui_vfos[i];
      memset(view, 0, sizeof(*view));
      view->vfo = (char)('A' + i);

      if (b && b->online && b->pid > 0) {
         view->connected = true;
         view->frequency_hz = b->frequency_hz;
         g_strlcpy(view->mode, b->mode, sizeof(view->mode));
         g_strlcpy(view->rx_modes, b->caps.rx_modes, sizeof(view->rx_modes));
         /* Core-thread directory lookup; only copied metadata is exposed to GTK, never the directory entry or bridge instance pointers. */
         const receiver_directory_entry_t *receiver = b->url ? receiver_directory_find_url(b->url) : NULL;

         if (receiver) {
            g_strlcpy(view->receiver_name, receiver->name ? receiver->name : "", sizeof(view->receiver_name));
            g_strlcpy(view->receiver_location, receiver->location ? receiver->location : "", sizeof(view->receiver_location));
         }
         view->waterfall = (b->caps.flags & RRP_BRIDGE_WATERFALL) != 0;
         view->min_zoom = b->caps.waterfall_zoom_min;
         view->max_zoom = b->caps.waterfall_zoom_max;
      }
      /* A spawned/retrying worker is not a connected receiver. */
      bridge_ui_urls_live[i] = b && b->online && b->pid > 0 && b->url;
      bridge_ui_urls_connecting[i] = b && !b->online && !b->stopping && b->pid > 0 && b->url;
      bridge_ui_urls_reconnecting[i] = bridge_ui_urls_connecting[i] && b->ever_online;
      bridge_ui_urls[i][0] = 0;

      if (bridge_ui_urls_live[i] || bridge_ui_urls_connecting[i]) {
         g_strlcpy(bridge_ui_urls[i], b->url, sizeof(bridge_ui_urls[i]));
      }
   }

   g_mutex_unlock(&bridge_ui_lock);
}

bool rrclient_local_bridge_ui_state(rr_local_bridge_ui_state_t *out) {
   if (!out) {
      return false;
   }
   g_mutex_lock(&bridge_ui_lock);
   *out = bridge_ui;
   g_mutex_unlock(&bridge_ui_lock);

   return out->connected;
}

bool rrclient_local_bridge_ui_state_vfo(char vfo, rr_local_bridge_ui_state_t *out) {
   if (!out || vfo < 'A' || vfo > 'Z') {
      return false;
   }
   g_mutex_lock(&bridge_ui_lock);
   *out = bridge_ui_vfos[vfo - 'A'];
   g_mutex_unlock(&bridge_ui_lock);

   return out->connected;
}

bool rrclient_local_bridge_ui_connected(const char *url) {
   if (!url || !*url) {
      return false;
   }
   bool found = false;
   g_mutex_lock(&bridge_ui_lock);

   for (unsigned i = 0; i < G_N_ELEMENTS(bridge_ui_urls_live); i++) {
      if (bridge_ui_urls_live[i] && !strcmp(url, bridge_ui_urls[i])) {
         found = true;
         break;
      }
   }

   g_mutex_unlock(&bridge_ui_lock);

   return found;
}

bool rrclient_local_bridge_ui_connecting(const char *url) {
   if (!url) {
      return false;
   }
   bool found = false;
   g_mutex_lock(&bridge_ui_lock);
   for (unsigned i = 0; i < G_N_ELEMENTS(bridge_ui_urls_connecting); i++) {
      if (bridge_ui_urls_connecting[i] && !strcmp(url, bridge_ui_urls[i])) {
         found = true;
         break;
      }
   }
   g_mutex_unlock(&bridge_ui_lock);
   return found;
}

bool rrclient_local_bridge_ui_reconnecting(const char *url) {
   if (!url) {
      return false;
   }
   bool found = false;
   g_mutex_lock(&bridge_ui_lock);
   for (unsigned i = 0; i < G_N_ELEMENTS(bridge_ui_urls_reconnecting); i++) {
      if (bridge_ui_urls_reconnecting[i] && !strcmp(url, bridge_ui_urls[i])) {
         found = true;
         break;
      }
   }
   g_mutex_unlock(&bridge_ui_lock);
   return found;
}

bool rrclient_local_bridge_request_waterfall_vfo(char vfo, bool enabled, unsigned zoom, uint64_t center_hz) {
   rr_local_bridge_waterfall_request_t request = {.enabled = enabled, .zoom = zoom, .center_hz = center_hz, .vfo = vfo};
   rr_event_message_t event = {.name = RRCLIENT_LOCAL_BRIDGE_WATERFALL_REQUEST, .payload = &request, .length = sizeof(request)};
   event_emit_message(&event);

   return true; /* Queued; the core validates receiver capabilities. */
}

bool rrclient_local_bridge_request_waterfall(bool enabled, unsigned zoom, uint64_t center_hz) {
   return rrclient_local_bridge_request_waterfall_vfo(0, enabled, zoom, center_hz);
}

static void bridge_waterfall_request(const rr_event_message_t *message, void *unused) {
   (void)unused;

   if (!message || !message->payload || message->length != sizeof(rr_local_bridge_waterfall_request_t)) {
      return;
   }
   const rr_local_bridge_waterfall_request_t *req = message->payload;
   char vfo = req->vfo ? req->vfo : rrclient_room_active_vfo("&local-sdr");
   unsigned slot = (unsigned)(vfo - 'A');
   bridge_instance *b = slot < G_N_ELEMENTS(bridges) ? bridges[slot] : NULL;

   if (!b || !b->online || b->control < 0 || !(b->caps.flags & RRP_BRIDGE_WATERFALL) || req->zoom < b->caps.waterfall_zoom_min ||
       req->zoom > b->caps.waterfall_zoom_max) {
      return;
   }
   rrp_bridge_ipc_message_t command;
   rrp_bridge_ipc_init(&command, RRP_BRIDGE_IPC_WATERFALL);
   g_strlcpy(command.name, "local", sizeof(command.name));
   g_strlcpy(command.driver, b->driver, sizeof(command.driver));
   command.available = req->enabled;
   command.flags = req->zoom;
   command.frequency_hz = req->center_hz;
   rrp_bridge_ipc_send(b->control, &command);
}

/* The local bridge PCM socket must be drained on the core scheduler, not GTK's global default context: compositor/window activity can stall GTK enough to
 * starve the RX mixer even when the audio worker stays on time. Explicit source attachment also keeps the child lifecycle on that owner. */
static guint bridge_core_timer(guint interval_ms, GSourceFunc fn, gpointer user) {
   GSource *source = g_timeout_source_new(interval_ms);
   g_source_set_priority(source, G_PRIORITY_HIGH);
   g_source_set_callback(source, fn, user, NULL);
   guint id = g_source_attach(source, rrclient_core_context());
   g_source_unref(source);

   return id;
}

static guint bridge_core_kill_timer(GSourceFunc fn, gpointer user) {
   GSource *source = g_timeout_source_new_seconds(2);
   g_source_set_callback(source, fn, user, NULL);
   guint id = g_source_attach(source, rrclient_core_context());
   g_source_unref(source);

   return id;
}

static void bridge_core_remove_source(guint id) {
   if (!id) {
      return;
   }
   GSource *source = g_main_context_find_source_by_id(rrclient_core_context(), id);

   if (source) {
      g_source_destroy(source);
   }
}

static void local_bridge_active_event(void) {
   bridge_publish_ui();
   char vfo = rrclient_room_active_vfo("&local-sdr");
   unsigned slot = (unsigned)(vfo - 'A');
   bridge_instance *b = slot < G_N_ELEMENTS(bridges) ? bridges[slot] : NULL;
   rrclient_local_bridge_active_t active = {.vfo = vfo};

   if (b) {
      active.connected = b->online && b->pid > 0;
      g_strlcpy(active.driver, b->driver, sizeof(active.driver));
   }
   rr_event_message_t message = {.name = RRCLIENT_LOCAL_BRIDGE_ACTIVE_EVENT, .payload = &active, .length = sizeof(active)};
   event_emit_message(&message);
}

static void local_bridge_vfo_changed(void) {
   /* Publish the new active VFO/capability snapshot before GTK listeners inspect it in response to the change notification. */
   local_bridge_active_event();
   event_emit("client.local-bridge.vfo", NULL, NULL);
}

bool rrclient_local_bridge_select_vfo(char vfo) {
   unsigned slot = (unsigned)(vfo - 'A');
   if (slot >= G_N_ELEMENTS(bridges) || !bridges[slot] || !bridges[slot]->online) {
      return false;
   }
   rrclient_room_set_active_vfo("&local-sdr", vfo);
   local_bridge_vfo_changed();
   return true;
}
static void local_bridge_active_request(const rr_event_message_t *unused, void *user) {
   (void)unused;
   (void)user;
   local_bridge_active_event();
}

static void local_room_refresh(void) {
   uint32_t mask = 0;
   char bindings[512] = "";

   for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
      bridge_instance *b = bridges[i];

      if (!b || !b->online) {
         continue;
      }
      mask |= UINT32_C(1) << i;
      char token[32];
      g_snprintf(token, sizeof(token), "%slocal.sdr.vfo_%c", *bindings ? " " : "", 'a' + i);

      if (strlen(bindings) + strlen(token) < sizeof(bindings)) {
         strcat(bindings, token);
      }
   }

   rrclient_room_join("&local-sdr");
   rrclient_room_set_vfos("&local-sdr", bindings);
   rrclient_room_set_vfo_mask("&local-sdr", mask);
   unsigned selected = (unsigned)(rrclient_room_active_vfo("&local-sdr") - 'A');
   if (mask && (selected >= 26 || !(mask & (UINT32_C(1) << selected)))) {
      for (unsigned i = 0; i < 26; i++) {
         if (mask & (UINT32_C(1) << i)) {
            rrclient_room_set_active_vfo("&local-sdr", (char)('A' + i));
            break;
         }
      }
   }
   rrclient_room_set_control_flags("&local-sdr", false, mask != 0);
   rrclient_room_set_offline("&local-sdr", mask == 0);
   local_bridge_vfo_changed();
   event_emit("client.audio.streams.changed", NULL, NULL);
}

static bridge_instance *bridge_active(void) {
   unsigned slot = (unsigned)(rrclient_room_active_vfo("&local-sdr") - 'A');

   return slot < G_N_ELEMENTS(bridges) ? bridges[slot] : NULL;
}

static void kiwi_control_status(const rr_event_message_t *unused, void *user) {
   (void)unused;
   (void)user;
   char vfo = rrclient_room_active_vfo("&local-sdr");
   unsigned slot = (unsigned)(vfo - 'A');
   bridge_instance *b = slot < G_N_ELEMENTS(bridges) ? bridges[slot] : NULL;
   rrclient_kiwi_control_status_t status = {.vfo = vfo};

   if (b && b->online && b->pid > 0 && !g_ascii_strcasecmp(b->driver, "kiwi")) {
      status.available = true;
      status.frequency_hz = b->frequency_hz;
      g_strlcpy(status.mode, b->mode, sizeof(status.mode));
   }

   rr_event_message_t msg = {.name = RRCLIENT_KIWI_STATUS_EVENT, .payload = &status, .length = sizeof(status)};
   event_emit_message(&msg);
}

static void kiwi_control_request(const rr_event_message_t *message, void *user) {
   (void)user;

   if (!message->payload || message->length != sizeof(rrclient_kiwi_control_request_t)) {
      return;
   }
   const rrclient_kiwi_control_request_t *req = message->payload;
   unsigned slot = (unsigned)(req->vfo - 'A');
   bridge_instance *b = slot < G_N_ELEMENTS(bridges) ? bridges[slot] : NULL;

   if (!b || !b->online || b->control < 0 || g_ascii_strcasecmp(b->driver, "kiwi")) {
      return;
   }

   if (!memchr(req->control, 0, sizeof(req->control)) || !memchr(req->value, 0, sizeof(req->value))) {
      return;
   }
   rrp_bridge_ipc_message_t cmd;
   rrp_bridge_ipc_init(&cmd, RRP_BRIDGE_IPC_CONTROL);
   g_strlcpy(cmd.name, "local", sizeof(cmd.name));
   g_strlcpy(cmd.driver, b->driver, sizeof(cmd.driver));
   g_strlcpy(cmd.metadata_key, req->control, sizeof(cmd.metadata_key));
   g_strlcpy(cmd.metadata_value, req->value, sizeof(cmd.metadata_value));

   if (!rrp_bridge_ipc_send(b->control, &cmd)) {
      Log(LOG_WARN, "local.bridge", "Kiwi VFO %c: failed to queue control %s", req->vfo, req->control);
   } else if (b->url) {
      kiwi_session_settings_t *settings = kiwi_settings_for(b->url, TRUE);
      g_hash_table_replace(settings->controls, g_strdup(req->control), g_strdup(req->value));
   }
}

bool rrclient_local_bridge_request_tune(rr_local_tune_kind_t kind, char vfo, uint64_t hz, const char *value) {
   if (kind != RR_LOCAL_TUNE_FREQUENCY && kind != RR_LOCAL_TUNE_MODE && kind != RR_LOCAL_TUNE_WIDTH) {
      return false;
   }

   if (value && strlen(value) >= sizeof(((rr_local_tune_request_t *)0)->value)) {
      return false;
   }
   rr_local_tune_request_t req = {.kind = kind, .vfo = vfo, .hz = hz};

   if (value) {
      g_strlcpy(req.value, value, sizeof(req.value));
   }
   rr_event_message_t message = {.name = RRCLIENT_LOCAL_BRIDGE_TUNE_REQUEST, .payload = &req, .length = sizeof(req)};
   event_emit_message(&message);

   return true;
}

static void local_bridge_tune_request(const rr_event_message_t *message, void *unused) {
   (void)unused;

   if (!message || !message->payload || message->length != sizeof(rr_local_tune_request_t)) {
      return;
   }
   const rr_local_tune_request_t *req = message->payload;

   if (!memchr(req->value, 0, sizeof(req->value))) {
      return;
   }
   char vfo = req->vfo ? req->vfo : rrclient_room_active_vfo("&local-sdr");

   switch (req->kind) {
      case RR_LOCAL_TUNE_FREQUENCY: {
         if (!rrclient_local_bridge_set_frequency(vfo, req->hz)) {
            /* A spectrum click may have shown a provisional frequency;
             * publish the unchanged authoritative state on rejection. */
            bridge_publish_ui();
            local_bridge_vfo_changed();
         }
         break;
      }
      case RR_LOCAL_TUNE_MODE: {
         if (!rrclient_local_bridge_set_mode(vfo, req->value)) {
            Log(LOG_WARN,"local.bridge","local.sdr.%c mode request '%s' failed; restoring receiver's reported mode",vfo,req->value);
            bridge_publish_ui();
            local_bridge_vfo_changed();
         }
         break;
      }
      case RR_LOCAL_TUNE_WIDTH: {
         rrclient_local_bridge_set_width(vfo, req->value);
         break;
      }
      default: {
         break;
      }
   }
}

/* Surface failures that occur before any network socket is opened. The
 * GTK directory listens for this event; TUI users also see &local-sdr. */
static bool local_bridge_start_failed(const char *driver, const char *reason) {
   char text[384];
   g_snprintf(text, sizeof(text), "Local SDR [%s]: %s (see Client Log: local.bridge and local.bridge.stdio)", driver && *driver ? driver : "unknown", reason);
   Log(LOG_WARN, "local.bridge", "%s", text);
   ui_print("&local-sdr", "%s", text);
   event_emit("client.receiver-directory.failed", NULL, text);
   return false;
}

static void local_bridge_lifecycle_request(const rr_event_message_t *message, void *unused) {
   (void)unused;

   if (!message || !message->payload || message->length != sizeof(rrclient_local_bridge_lifecycle_request_t)) {
      return;
   }
   const rrclient_local_bridge_lifecycle_request_t *req = message->payload;

   if (!memchr(req->url, 0, sizeof(req->url)) || !memchr(req->driver, 0, sizeof(req->driver))) {
      return;
   }

   if (req->disconnect) {
      rrclient_local_bridge_disconnect_url(req->url);
   } else {
      rrclient_local_bridge_connect_driver(req->url, req->driver);
   }
}

void rrclient_local_bridge_controls_init(void) {
   event_on_message_domain_token(RRCLIENT_KIWI_CONTROL_EVENT, kiwi_control_request, NULL, "core");
   event_on_message_domain_token(RRCLIENT_KIWI_STATUS_REQUEST, kiwi_control_status, NULL, "core");
   event_on_message_domain_token(RRCLIENT_LOCAL_BRIDGE_ACTIVE_REQUEST, local_bridge_active_request, NULL, "core");
   event_on_message_domain_token(RRCLIENT_LOCAL_BRIDGE_LIFECYCLE_REQUEST, local_bridge_lifecycle_request, NULL, "core");
   event_on_message_domain_token(RRCLIENT_LOCAL_BRIDGE_TUNE_REQUEST, local_bridge_tune_request, NULL, "core");
   event_on_message_domain_token(RRCLIENT_LOCAL_BRIDGE_WATERFALL_REQUEST, bridge_waterfall_request, NULL, "core");
}

bool rrclient_local_bridge_connected(const char *url) {
   if (!url) {
      return false;
   }

   for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
      if (bridges[i] && bridges[i]->pid > 0 && bridges[i]->url && !strcmp(bridges[i]->url, url)) {
         return true;
      }
   }

   return false;
}

bool rrclient_local_bridge_waterfall_caps(unsigned *min_zoom, unsigned *max_zoom) {
   bridge_instance *b = bridge_active();

   if (!b || !(b->caps.flags & RRP_BRIDGE_WATERFALL)) {
      return false;
   }

   if (min_zoom) {
      *min_zoom = b->caps.waterfall_zoom_min;
   }

   if (max_zoom) {
      *max_zoom = b->caps.waterfall_zoom_max;
   }

   return true;
}

bool rrclient_local_bridge_waterfall_at(bool enabled, unsigned zoom, uint64_t center_hz) {
   bridge_instance *b = bridge_active();

   if (!b || b->control < 0 || !(b->caps.flags & RRP_BRIDGE_WATERFALL) || zoom < b->caps.waterfall_zoom_min || zoom > b->caps.waterfall_zoom_max) {
      return false;
   }
   rrp_bridge_ipc_message_t msg;
   rrp_bridge_ipc_init(&msg, RRP_BRIDGE_IPC_WATERFALL);
   g_strlcpy(msg.name, "local", sizeof(msg.name));
   g_strlcpy(msg.driver, b->driver, sizeof(msg.driver));
   msg.available = enabled;
   msg.flags = zoom;
   msg.frequency_hz = center_hz;

   return rrp_bridge_ipc_send(b->control, &msg);
}

bool rrclient_local_bridge_waterfall(bool enabled, unsigned zoom) {
   return rrclient_local_bridge_waterfall_at(enabled, zoom, 0);
}

bool rrclient_local_bridge_active(void) {
   bridge_instance *b = bridge_active();

   return b && b->pid > 0 && b->online;
}

bool rrclient_local_bridge_state_vfo(char vfo, uint64_t *hz, const char **mode) {
   unsigned slot = (unsigned)(vfo - 'A');

   if (slot >= G_N_ELEMENTS(bridges)) {
      return false;
   }
   bridge_instance *b = bridges[slot];

   if (!b || !b->online || b->pid <= 0) {
      return false;
   }

   if (hz) {
      *hz = b->frequency_hz;
   }

   if (mode) {
      *mode = b->mode;
   }

   return true;
}

bool rrclient_local_bridge_state(uint64_t *hz, const char **mode) {
   return rrclient_local_bridge_state_vfo(rrclient_room_active_vfo("&local-sdr"), hz, mode);
}

bool rrclient_local_bridge_tune_vfo(char vfo, uint64_t hz, const char *mode) {
   unsigned slot = (unsigned)(vfo - 'A');

   if (slot >= G_N_ELEMENTS(bridges)) {
      return false;
   }
   bridge_instance *b = bridges[slot];
   const char *reason = !b                                                        ? "VFO has no bridge"
                        : !b->online                                              ? "receiver offline"
                        : b->control < 0                                          ? "control channel unavailable"
                        : !(b->caps.flags & RRP_BRIDGE_RX)                        ? "RX capability not advertised"
                        : hz < b->caps.rx_min_hz || hz > b->caps.rx_max_hz        ? "frequency outside supported range"
                        : !mode || !rrp_bridge_mode_valid(b->caps.rx_modes, mode) ? "mode unsupported by receiver"
                                                                                  : NULL;

   if (reason) {
      Log(LOG_WARN, "local.bridge", "local.sdr.%c tune rejected: %s (hz=%llu mode=%s caps=%u range=%llu-%llu modes='%s')", vfo, reason, (unsigned long long)hz,
          mode ? mode : "(null)", b ? b->caps.flags : 0u, (unsigned long long)(b ? b->caps.rx_min_hz : 0), (unsigned long long)(b ? b->caps.rx_max_hz : 0),
          b ? b->caps.rx_modes : "");
      ui_print("&local-sdr", "local.sdr.%c: cannot tune: %s", vfo, reason);

      return false;
   }

   if (b->pending) {
      b->queued_tune = true;
      b->queued_hz = hz;
      g_strlcpy(b->queued_mode, mode, sizeof(b->queued_mode));

      return true;
   }
   rrp_bridge_ipc_message_t command;
   rrp_bridge_ipc_init(&command, RRP_BRIDGE_IPC_SET);
   g_strlcpy(command.name, "local", sizeof(command.name));
   g_strlcpy(command.driver, b->driver, sizeof(command.driver));
   command.request = ++b->serial;
   command.frequency_hz = hz;
   g_strlcpy(command.mode, mode, sizeof(command.mode));

   if (!rrp_bridge_ipc_send(b->control, &command)) {
      Log(LOG_WARN,"local.bridge","%s [%s] tune send failed: request=%" G_GUINT64_FORMAT " target=%" G_GUINT64_FORMAT " Hz mode=%s fd=%d",
          b->stream,b->driver,command.request,hz,mode,b->control);
      ui_print("&local-sdr","%s: unable to send tune command to SDR helper",b->stream);
      return false;
   }
   Log(LOG_INFO,"local.bridge","%s [%s] tune sent: request=%" G_GUINT64_FORMAT " target=%" G_GUINT64_FORMAT " Hz mode=%s",
       b->stream,b->driver,command.request,hz,mode);
   b->pending = command.request;
   b->pending_hz = hz;
   g_strlcpy(b->pending_mode, mode, sizeof(b->pending_mode));

   return true;
}

bool rrclient_local_bridge_tune(uint64_t hz, const char *mode) {
   return rrclient_local_bridge_tune_vfo(rrclient_room_active_vfo("&local-sdr"), hz, mode);
}

/* Frontend-independent controls: GTK, TUI and commands all target a VFO ID. */
bool rrclient_local_bridge_set_frequency(char vfo, uint64_t hz) {
   unsigned slot = (unsigned)(vfo - 'A');

   if (slot >= G_N_ELEMENTS(bridges) || !bridges[slot]) {
      return false;
   }
   bridge_instance *b = bridges[slot];
   const char *mode = b->queued_tune ? b->queued_mode : b->pending ? b->pending_mode : b->mode;

   return rrclient_local_bridge_tune_vfo(vfo, hz, mode);
}

bool rrclient_local_bridge_mode_supported(char vfo, const char *mode) {
   unsigned slot = (unsigned)(vfo - 'A');
   return slot < G_N_ELEMENTS(bridges) && bridges[slot] && mode && rrp_bridge_mode_valid(bridges[slot]->caps.rx_modes, mode);
}
bool rrclient_local_bridge_set_mode(char vfo, const char *mode) {
   unsigned slot = (unsigned)(vfo - 'A');

   if (slot >= G_N_ELEMENTS(bridges) || !bridges[slot]) {
      return false;
   }
   bridge_instance *b = bridges[slot];
   uint64_t hz = b->queued_tune ? b->queued_hz : b->pending ? b->pending_hz : b->frequency_hz;

   return hz && rrclient_local_bridge_tune_vfo(vfo, hz, mode);
}

bool rrclient_local_bridge_set_width(char vfo, const char *width) {
   /* The bridge SET IPC currently carries frequency and mode, not passband. Do not silently report success or send a command to a remote rig. */
   Log(LOG_WARN, "local.bridge", "local.sdr.%c cannot set width %s: bridge protocol has no width field", vfo, width ? width : "(null)");
   ui_print("&local-sdr", "local.sdr.%c: width control is not supported by this bridge protocol yet", vfo);

   return false;
}

/* The local room uses the same chat command spelling as remote rig rooms. This dispatcher is frontend-agnostic; commands never cross the wire. */
static bool local_rig_action(const rr_rig_cmd_t *cmd, void *unused) {
   (void)unused;
   char vfo = rrclient_room_active_vfo("&local-sdr");

   if (cmd->kind == RR_RIG_STATUS) {
      for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
         bridge_instance *b = bridges[i];

         if (b) {
            ui_print("&local-sdr", "local.sdr.%c: %s, %llu Hz %s (%s)", 'A' + i, b->online ? "online" : "connecting", (unsigned long long)b->frequency_hz,
                     *b->mode ? b->mode : "unknown", b->url ? b->url : "");
         }
      }

      return true;
   }

   if (cmd->kind == RR_RIG_VFO) {
      char target = g_ascii_toupper(cmd->value[0]);

      if (cmd->value[1] || target < 'A' || target > 'Z' || !rrclient_local_bridge_state_vfo(target, NULL, NULL)) {
         ui_print("&local-sdr", "VFO %s is not connected", cmd->value);

         return false;
      }
      rrclient_room_set_active_vfo("&local-sdr", target);
      local_bridge_vfo_changed();
      ui_print("&local-sdr", "Selected local.sdr.%c", target);

      return true;
   }
   bool ok = false;

   if (cmd->kind == RR_RIG_FREQ) {
      uint64_t hz;
      ok = rr_rig_parse_frequency(cmd->value, &hz) && rrclient_local_bridge_set_frequency(vfo, hz);
   } else if (cmd->kind == RR_RIG_MODE) {
      ok = rrclient_local_bridge_set_mode(vfo, cmd->value);
   } else if (cmd->kind == RR_RIG_WIDTH) {
      ok = rrclient_local_bridge_set_width(vfo, cmd->value);
   }

   if (!ok) {
      ui_print("&local-sdr", "local.sdr.%c: failed to apply command value %s", vfo, cmd->value);
   }

   return ok;
}

bool rrclient_local_bridge_command(const char *line) {
   if (!line || *line != '!') {
      return false;
   }

   if (rr_rig_cmd_kind(line + 1) < 0) {
      /* The first keyword may be followed by whitespace. */
      char name[32];
      size_t n = 0;

      for (const char *p = line + 1; *p && !isspace((unsigned char)*p) && n + 1 < sizeof(name); p++) {
         name[n++] = *p;
      }

      name[n] = '\0';

      if (rr_rig_cmd_kind(name) < 0) {
         return false;
      }
   }

   if (!rr_rig_parse_commands(line, local_rig_action, NULL)) {
      ui_print("&local-sdr", "Invalid, unsupported or failed local rig command: %s", line);
   }

   return true;
}

static bool directory_matches(const receiver_directory_entry_t *r, const char *needle) {
   const char *fields[] = {r->name, r->url, r->description, r->location, r->country, r->grid, r->antenna, r->hardware, r->driver};

   for (size_t i = 0; i < G_N_ELEMENTS(fields); i++) {
      if (!fields[i]) {
         continue;
      }
      char *haystack = g_utf8_casefold(fields[i], -1);
      bool found = strstr(haystack, needle) != NULL;
      g_free(haystack);

      if (found) {
         return true;
      }
   }

   return false;
}

#define BRIDGE_DIR_PAGE_SIZE 20u
static struct {
   char *driver, *search;
   GArray *indices;
   size_t page;
} bridge_dir_view;
static void bridge_directory_list(int argc, char **argv, const char *driver) {
   const char *action = argc > 3 ? argv[3] : "";
   bool next = !g_ascii_strcasecmp(action, "next") || !g_ascii_strcasecmp(action, "n");
   bool prev = !g_ascii_strcasecmp(action, "prev") || !g_ascii_strcasecmp(action, "p");
   bool list = !g_ascii_strcasecmp(action, "list") || !g_ascii_strcasecmp(action, "l");

   if (!list && !next && !prev) {
      ui_print(ui_active_window_name(), "Usage: /bridge %s dir list [search] | next | prev | open <number>", driver);

      return;
   }

   if (list) {
      g_free(bridge_dir_view.driver);
      g_free(bridge_dir_view.search);

      if (bridge_dir_view.indices) {
         g_array_free(bridge_dir_view.indices, TRUE);
      }
      bridge_dir_view.driver = g_strdup(driver);
      bridge_dir_view.indices = g_array_new(FALSE, FALSE, sizeof(size_t));
      GString *terms = g_string_new(NULL);

      for (int i = 4; i < argc; i++) {
         if (terms->len) {
            g_string_append_c(terms, ' ');
         }
         g_string_append(terms, argv[i]);
      }

      bridge_dir_view.search = g_utf8_casefold(terms->str, -1);
      g_string_free(terms, TRUE);
      bridge_dir_view.page = 0;

      for (size_t i = 0, total = receiver_directory_count(); i < total; i++) {
         const receiver_directory_entry_t *entry = receiver_directory_receiver(i);

         if (!entry || entry->deleted || !entry->driver || g_ascii_strcasecmp(entry->driver, driver) ||
             (*bridge_dir_view.search && !directory_matches(entry, bridge_dir_view.search))) {
            continue;
         }
         g_array_append_val(bridge_dir_view.indices, i);
      }
   } else if (!bridge_dir_view.indices || !bridge_dir_view.driver || g_ascii_strcasecmp(bridge_dir_view.driver, driver)) {
      ui_print(ui_active_window_name(), "Run /bridge %s dir list [search] first", driver);

      return;
   } else if (next) {
      if ((bridge_dir_view.page + 1) * BRIDGE_DIR_PAGE_SIZE < bridge_dir_view.indices->len) {
         bridge_dir_view.page++;
      }
   } else if (bridge_dir_view.page) {
      bridge_dir_view.page--;
   }

   size_t count = bridge_dir_view.indices->len;
   size_t first = bridge_dir_view.page * BRIDGE_DIR_PAGE_SIZE;
   size_t end = MIN(count, first + BRIDGE_DIR_PAGE_SIZE);

   for (size_t pos = first; pos < end; pos++) {
      size_t idx = g_array_index(bridge_dir_view.indices, size_t, pos);
      const receiver_directory_entry_t *entry = receiver_directory_receiver(idx);

      if (!entry) {
         continue;
      }
      ui_print(ui_active_window_name(), "%zu. [%s] %s | %s | %s | users %d/%d%s", pos + 1, driver, entry->name && *entry->name ? entry->name : "Unnamed SDR",
               entry->location && *entry->location ? entry->location : "unknown location", entry->url ? entry->url : "", entry->users, entry->users_max,
               entry->offline ? " [offline]" : "");
   }

   ui_print(ui_active_window_name(), "%s directory: %zu results, page %zu/%zu. /bridge %s dir next|prev|open <number>", driver, count, bridge_dir_view.page + 1,
            MAX((size_t)1, (count + BRIDGE_DIR_PAGE_SIZE - 1) / BRIDGE_DIR_PAGE_SIZE), driver);
}

static void bridge_directory_open(int argc, char **argv, const char *driver) {
   if (argc != 5 || !bridge_dir_view.indices || !bridge_dir_view.driver || g_ascii_strcasecmp(driver, bridge_dir_view.driver)) {
      ui_print(ui_active_window_name(), "Run /bridge %s dir list [search], then /bridge %s dir open <number>", driver, driver);

      return;
   }
   char *end = NULL;
   errno = 0;
   unsigned long number = strtoul(argv[4], &end, 10);

   if (errno || !*argv[4] || *end || !number || number > bridge_dir_view.indices->len) {
      ui_print(ui_active_window_name(), "Invalid directory result number: %s", argv[4]);

      return;
   }
   size_t idx = g_array_index(bridge_dir_view.indices, size_t, number - 1);
   const receiver_directory_entry_t *entry = receiver_directory_receiver(idx);

   if (!entry || entry->deleted || !entry->url || !entry->driver || g_ascii_strcasecmp(entry->driver, driver)) {
      ui_print(ui_active_window_name(), "Directory entry unavailable; run list again");

      return;
   }
   char *url = g_strdup(entry->url);

   if (!rrclient_local_bridge_connect_driver(url, driver)) {
      ui_print(ui_active_window_name(), "Cannot connect to %s", url);
   }
   g_free(url);
}

/* Raw child diagnostics (including startup/exec failures) are not IPC.
 * Bound work per tick and retain partial lines across reads. */
static void bridge_diagnostic_emit(bridge_instance *b) {
   if (!b->diagnostic_len) {
      return;
   }
   b->diagnostic[b->diagnostic_len] = 0;
   /* Retain the child's exact failure reason across IPC teardown. */
   if (!b->ever_online) {
      g_strlcpy(b->startup_error, b->diagnostic, sizeof(b->startup_error));
   }
   /* A child writes normal lifecycle INFO to stderr during startup. Do not
    * mislabel it WARN merely because the first audio frame has not arrived. */
   logpriority_t priority = strstr(b->diagnostic,"@crit>") || strstr(b->diagnostic,"@error>") ||
                            strstr(b->diagnostic,"@crit]") || strstr(b->diagnostic,"@error]") ? LOG_CRIT :
                            strstr(b->diagnostic,"@warn>") || strstr(b->diagnostic,"@warn]") ? LOG_WARN :
                            strstr(b->diagnostic,"@debug>") || strstr(b->diagnostic,"@debug]") ? LOG_DEBUG : LOG_INFO;
   Log(priority, "local.bridge.stdio", "%s: %s", b->stream, b->diagnostic);
   b->diagnostic_len = 0;
}
static void bridge_diagnostic_drain(bridge_instance *b) {
   if (b->diagnostic_fd < 0) {
      return;
   }
   char buf[4096];
   for (unsigned n = 0; n < 4; n++) {
      ssize_t count = read(b->diagnostic_fd, buf, sizeof(buf));
      if (count < 0) {
         if (errno == EAGAIN || errno == EINTR) {
            return;
         }
#if EWOULDBLOCK != EAGAIN
         if (errno == EWOULDBLOCK) {
            return;
         }
#endif
      }
      if (count <= 0) {
         bridge_diagnostic_emit(b);
         close(b->diagnostic_fd);
         b->diagnostic_fd = -1;
         return;
      }
      for (ssize_t i = 0; i < count; i++) {
         unsigned char c = buf[i];
         if (c == '\n') {
            bridge_diagnostic_emit(b);
            continue;
         }
         if (c == '\r') {
            continue;
         }
         if (c < 32 || c == 127) {
            c = ' ';
         }
         b->diagnostic[b->diagnostic_len++] = c;
         if (b->diagnostic_len == sizeof(b->diagnostic) - 1) {
            bridge_diagnostic_emit(b);
         }
      }
   }
}
static void bridge_stop(bridge_instance *b);
bool rrclient_local_bridge_cli(int argc, char **argv) {
   if (argc < 3) {
      ui_print(ui_active_window_name(), "Usage: /bridge <driver> dir list [search] | list [c] | open <url> | close <VFO|url|all> | caps [VFO]");

      return true;
   }
   const char *driver = argv[1], *action = argv[2];

   if (!g_ascii_strcasecmp(action, "dir") || !g_ascii_strcasecmp(action, "directory")) {
      if (argc > 3 && (!g_ascii_strcasecmp(argv[3], "open") || !g_ascii_strcasecmp(argv[3], "o"))) {
         bridge_directory_open(argc, argv, driver);
      } else {
         bridge_directory_list(argc, argv, driver);
      }

      return true;
   }

   if (!g_ascii_strcasecmp(action, "list") || !g_ascii_strcasecmp(action, "l")) {
      bool connected = argc > 3 && (!g_ascii_strcasecmp(argv[3], "c") || !g_ascii_strcasecmp(argv[3], "connected"));
      unsigned count = 0;

      for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
         bridge_instance *b = bridges[i];

         if (!b || g_ascii_strcasecmp(b->driver, driver) || (connected && !b->online)) {
            continue;
         }
         ui_print(ui_active_window_name(), "%c: %s %s (%s)", 'A' + i, b->url ? b->url : "", b->online ? "connected" : "connecting", b->stream);
         count++;
      }

      if (!count) {
         ui_print(ui_active_window_name(), "No %s bridges %s", driver, connected ? "connected" : "open");
      }
   } else if (!g_ascii_strcasecmp(action, "open") || !g_ascii_strcasecmp(action, "o")) {
      if (argc != 4 || !rrclient_local_bridge_connect_driver(argv[3], driver)) {
         ui_print(ui_active_window_name(), "Usage: /bridge %s open <http[s]://host:port> (connection failed or invalid URL)", driver);
      }
   } else if (!g_ascii_strcasecmp(action, "close") || !g_ascii_strcasecmp(action, "c")) {
      if (argc != 4) {
         ui_print(ui_active_window_name(), "Usage: /bridge %s close <VFO|url|all>", driver);

         return true;
      }
      unsigned count = 0;

      for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
         bridge_instance *b = bridges[i];

         if (!b || g_ascii_strcasecmp(b->driver, driver)) {
            continue;
         }

         if (g_ascii_strcasecmp(argv[3], "all") && !(strlen(argv[3]) == 1 && g_ascii_toupper(argv[3][0]) == 'A' + (int)i) &&
             (!b->url || strcmp(b->url, argv[3]))) {
            continue;
         }
         bridge_stop(b);
         count++;
      }

      if (!count) {
         ui_print(ui_active_window_name(), "No matching %s bridge", driver);
      }
   } else if (!g_ascii_strcasecmp(action, "caps") || !g_ascii_strcasecmp(action, "capabilities")) {
      for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
         bridge_instance *b = bridges[i];

         if (!b || g_ascii_strcasecmp(b->driver, driver) || (argc > 3 && !(strlen(argv[3]) == 1 && g_ascii_toupper(argv[3][0]) == 'A' + (int)i))) {
            continue;
         }
         ui_print(ui_active_window_name(), "%c: flags=0x%x RX=%llu-%llu Hz modes=%s waterfall=%s zoom=%u..%u", 'A' + i, b->caps.flags,
                  (unsigned long long)b->caps.rx_min_hz, (unsigned long long)b->caps.rx_max_hz, b->caps.rx_modes,
                  (b->caps.flags & RRP_BRIDGE_WATERFALL) ? "yes" : "no", b->caps.waterfall_zoom_min, b->caps.waterfall_zoom_max);
      }
   } else {
      ui_print(ui_active_window_name(), "Unknown bridge action: %s", action);
   }

   return true;
}

uint32_t rrclient_local_bridge_stream_sample_rate(const char *stream_id) {
   if (!stream_id || !*stream_id) {
      return 0;
   }

   for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
      const bridge_instance *b = bridges[i];

      if (b && b->online && !strcmp(b->hq_stream, stream_id) && b->hq_ready) {
         return b->hq_rate;
      }
      if (b && b->online && !strcmp(b->stream, stream_id)) {
         return 16000;
      }
   }

   return 0;
}

bool rrclient_local_bridge_stream_has_iq(const char *stream_id) {
   if (!stream_id || !*stream_id) {
      return false;
   }
   for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
      const bridge_instance *b = bridges[i];
      if (b && b->online && b->iq_fd >= 0 &&
          (b->caps.flags & RRP_BRIDGE_RX_IQ) &&
          !strcmp(b->stream, stream_id)) {
         return true;
      }
   }
   return false;
}

size_t rrclient_local_bridge_streams(char ids[][64], char vfos[], size_t capacity) {
   size_t count = 0;

   for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
      if (!bridges[i] || !bridges[i]->online) {
         continue;
      }

      if (count < capacity) {
         if (ids) g_strlcpy(ids[count], bridges[i]->stream, 64);
         if (vfos) vfos[count] = (char)('A' + i);
      }
      count++;
      /* A native HQ producer is an independent source, never a renamed
       * 16 kHz stream. Saved narrowband wires must not attach to it. */
      if (bridges[i]->hq_ready) {
         if (count < capacity) {
            if (ids) g_strlcpy(ids[count], bridges[i]->hq_stream, 64);
            if (vfos) vfos[count] = (char)('A' + i);
         }
         count++;
      }
   }

   return count;
}

static void local_pcm(const char *name, const void *pcm, size_t bytes, void *user) {
   (void)name;
   bridge_instance *b = user;

   if (b && b->online && bytes && !(bytes % sizeof(int16_t))) {
      b->rx_pcm_frames++;
      b->rx_pcm_samples += bytes / sizeof(int16_t);
      if (audio_local_rx_push(b->stream, pcm, bytes / sizeof(int16_t))) {
         b->legacy_mix_queued++;
      } else {
         b->legacy_mix_skipped++;
         b->legacy_mix_skipped_samples += bytes / sizeof(int16_t);
      }
      gint64 now_us = g_get_monotonic_time();
      if (!b->rx_pcm_report_at) b->rx_pcm_report_at = now_us;
      if (now_us - b->rx_pcm_report_at >= 10 * G_USEC_PER_SEC) {
         rr_audio_stream_status_t status = {0};
         bool registered = audio_local_rx_status(b->stream, &status);
         /* The return value of audio_local_rx_push() describes only the
          * legacy mixer queue. The function has already fanned samples out
          * to graph consumers, so a skipped legacy queue is not PCM loss.
          * Keep this diagnostic at DEBUG; it is not a user-facing fault. */
         Log(LOG_DEBUG, "local.bridge.audio",
             "%s [%s] PCM: interval_ms=%lld callbacks=%llu samples=%llu legacy_mix_queued=%llu legacy_mix_skipped=%llu legacy_mix_skipped_samples=%llu legacy_route=%c input_rate=%u Hz legacy_queue=%zu legacy_dropped_total=%llu legacy_starvation_total=%llu",
             b->stream, b->driver, (long long)((now_us - b->rx_pcm_report_at) / 1000),
             (unsigned long long)b->rx_pcm_frames, (unsigned long long)b->rx_pcm_samples,
             (unsigned long long)b->legacy_mix_queued, (unsigned long long)b->legacy_mix_skipped,
             (unsigned long long)b->legacy_mix_skipped_samples, registered ? status.route : '?',
             b->rate, status.queued_frames, (unsigned long long)status.dropped_frames,
             (unsigned long long)status.starvation_events);
         b->rx_pcm_frames = b->legacy_mix_queued = b->legacy_mix_skipped = 0;
         b->rx_pcm_samples = b->legacy_mix_skipped_samples = 0;
         b->rx_pcm_report_at = now_us;
      }
   }
}

/* A disconnected bridge may ignore SIGTERM. Reap only in the child watch, and escalate without blocking GTK or signaling an unrelated reused PID. */
static gboolean bridge_kill_timeout(gpointer user) {
   bridge_instance *b = user;
   b->kill_timer = 0;

   if (b->process.pid > 0 && b->pid > 0) {
      kill(b->process.pid, SIGKILL);
   }

   return G_SOURCE_REMOVE;
}

static void bridge_stop(bridge_instance *b) {
   if (!b) {
      return;
   }
   if (!b->stopping) {
      Log(LOG_INFO, "local.bridge.lifecycle",
          "%s driver=%s shutdown requested pid=%ld online=%s audio=%s",
          b->stream,b->driver,(long)b->process.pid,b->online?"yes":"no",
          b->audio_ready?"ready":"unavailable");
      b->stopping=true;
   }
   /* Preserve the outgoing receiver's last observed settings for this session. */
   kiwi_settings_capture(b);

   if (b->timer) {
      bridge_core_remove_source(b->timer);
      b->timer = 0;
   }
   b->queued_tune = false;

   if (b->control >= 0) {
      rrp_bridge_ipc_message_t m;
      rrp_bridge_ipc_init(&m, RRP_BRIDGE_IPC_SHUTDOWN);
      rrp_bridge_ipc_send(b->control, &m);
      close(b->control);
      b->control = -1;
   }

   if (b->media >= 0) {
      close(b->media);
      b->media = -1;
   }

   if (b->spectrum >= 0) {
      close(b->spectrum);
      b->spectrum = -1;
   }
   if (b->iq_fd >= 0) {
      close(b->iq_fd);
      b->iq_fd = -1;
   }
   memset(&b->iq_dsp, 0, sizeof(b->iq_dsp));

   if (b->pcm_started) {
      fwdsp_processor_stop(b->resampler);
      b->pcm_started = false;
   }
   audio_local_rx_stop(b->stream);
   audio_local_rx_stop(b->hq_stream);
   b->hq_rate = 0;
   b->audio_ready = b->hq_ready = false;

   if (b->config) {
      g_unlink(b->config);
      g_clear_pointer(&b->config, g_free);
   }
   g_clear_pointer(&b->url, g_free);

   if (b->online || b->pid > 0) {
      ui_print("&local-sdr", "%s: disconnected", b->stream);
   }
   b->online = false;

   if (b->process.pid > 0) {
      kill(b->process.pid, SIGTERM);

      if (!b->kill_timer) {
         b->kill_timer = bridge_core_kill_timer(bridge_kill_timeout, b);
      }
   }
   b->pid = 0;

   if (b->slot < G_N_ELEMENTS(bridges) && bridges[b->slot] == b) {
      bridges[b->slot] = NULL;
   }
   local_room_refresh();
   bridge_publish_ui();
   /* A dead child can disappear without a user-initiated disconnect.
    * Invalidate GTK's directory snapshot for both that and normal teardown. */
   event_emit("client.receiver-directory.connection", NULL, "Local SDR bridge disconnected.");
}

void rrclient_local_bridge_disconnect_url(const char *url) {
   if (!url) {
      return;
   }

   for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
      bridge_instance *b = bridges[i];

      if (b && b->url && !strcmp(b->url, url)) {
         bridge_stop(b);

         return;
      }
   }
}

void rrclient_local_bridge_disconnect(void) {
   for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
      if (bridges[i]) {
         bridge_stop(bridges[i]);
      }
   }
}

static void local_child_exited(GPid pid, gint status, gpointer user) {
   bridge_instance *b = user;

   if (b) {
      char detail[96];

      if (WIFEXITED(status)) {
         g_snprintf(detail, sizeof(detail), "exit code %d", WEXITSTATUS(status));
      } else if (WIFSIGNALED(status)) {
         g_snprintf(detail, sizeof(detail), "signal %d%s", WTERMSIG(status),
#ifdef WCOREDUMP
                    WCOREDUMP(status) ? " (core dumped)" : ""
#else
                    ""
#endif
         );
      } else {
         g_snprintf(detail, sizeof(detail), "wait status %d", status);
      }
      gboolean expected = b->stopping;
      gboolean success = WIFEXITED(status) && WEXITSTATUS(status)==0;
      Log(!expected && !success ? LOG_WARN : LOG_INFO, "local.bridge.lifecycle",
          "%s driver=%s worker exited pid=%ld status=%s shutdown=%s result=%s",
          b->stream,b->driver,(long)pid,detail,expected?"requested":"unexpected",
          success?"success":expected?"terminated during shutdown":"failed");
      ui_print("&local-sdr", "%s: rrbridge terminated (%s)", b->stream, detail);
      /* A worker that never reached STATE=online generally died before the
       * first outbound connect (module, ABI, config or exec problem).
       * Preserve the child diagnostics and notify the directory UI. */
      bool never_online = !b->ever_online && !expected;
      if (!expected) bridge_terminal_failure(b,detail);
      bridge_diagnostic_drain(b);
      bridge_diagnostic_emit(b);
      bridge_stop(b);
      if (never_online) {
         char notice[384];
         g_snprintf(notice, sizeof(notice),
                    "SDR worker exited before reaching online state (%s)%s%s. "
                    "See local.bridge.stdio for all child diagnostics.",
                    detail, b->startup_error[0] ? ": " : "", b->startup_error);
         Log(LOG_WARN, "local.bridge", "%s", notice);
         event_emit("client.receiver-directory.failed", NULL, notice);
      }
   }

   if (b) {
      bridge_diagnostic_drain(b);
      bridge_diagnostic_emit(b);
      if (b->diagnostic_fd >= 0) {
         close(b->diagnostic_fd);
      }
      b->diagnostic_fd = -1;
      if (b->kill_timer) {
         bridge_core_remove_source(b->kill_timer);
         b->kill_timer = 0;
      }
      b->process.pid = -1; /* GChildWatch already reaped this child. */
      subproc_close(&b->process);
   }
   g_free(b);
   g_spawn_close_pid(pid);
}

/* The directory gives a receiver's approximate site, not a live GPS measurement. Only publish while the matching local VFO is active. */
bool rrclient_local_bridge_gps_active(void) {
   const char *room = rrclient_media_active_room();

   if (!room || strcmp(room, "&local-sdr")) {
      return false;
   }
   char vfo = rrclient_room_active_vfo("&local-sdr");
   unsigned slot = (unsigned)(vfo - 'A');
   bridge_instance *b = slot < G_N_ELEMENTS(bridges) ? bridges[slot] : NULL;

   return b && b->online && b->approximate_location;
}

static void local_bridge_gps_tick(bridge_instance *b) {
   /* Do not override a real rig's ttyGPS output while its tab is active. */
   const char *selected_room = rrclient_media_active_room();

   if (!b->online || !b->approximate_location || !selected_room || strcmp(selected_room, "&local-sdr") ||
       rrclient_room_active_vfo("&local-sdr") != (char)('A' + b->slot)) {
      return;
   }
   gint64 now = g_get_monotonic_time();

   if (b->gps_last_emit && now - b->gps_last_emit < G_USEC_PER_SEC) {
      return;
   }
   b->gps_last_emit = now;
   char sentence[128];

   if (!rr_gps_nmea_rmc(b->latitude_e7, b->longitude_e7, RR_GPS_POSITION_VALID | RR_GPS_POSITION_MANUAL, time(NULL), sentence, sizeof(sentence))) {
      return;
   }
   dict *data = dict_new();

   if (!data) {
      return;
   }
   dict_add(data, "gps.source", "active");
   dict_add(data, "gps.nmea", sentence);
   dict_add(data, "gps.grid", b->location_grid);
   dict_add_bool(data, "gps.approximate", true);
   dict_add_bool(data, "gps.selected", true);
   dict_add_bool(data, "gps.raw", false);
   event_emit_dict("serial.gps.output", NULL, data);
   dict_free(data);
}

static gboolean poll_local(gpointer unused) {
   bridge_instance *b = unused;

   if (b->pid <= 0) {
      return G_SOURCE_REMOVE;
   }
   bridge_diagnostic_drain(b);
   /* Apply a final bounded deadline to every local SDR adapter, not just
    * Kiwi. An unsuccessful child must not reserve a slot indefinitely. */
   if (!b->ever_online && b->connect_started_us && g_get_monotonic_time() - b->connect_started_us > 30 * G_USEC_PER_SEC) {
      char *notice = g_strdup_printf("%s: connection timed out after 30 seconds: %s", b->stream,
                                     b->connection_error[0] ? b->connection_error : "No receiver response");
      Log(LOG_WARN, "local.bridge", "%s", notice);
      bridge_terminal_failure(b,notice);
      bridge_stop(b);
      event_emit("client.receiver-directory.failed", NULL, notice);
      ui_print("&local-sdr", "%s", notice);
      g_free(notice);
      return G_SOURCE_REMOVE;
   }
   /* Standalone receivers may connect before audio_init has started the
    * speaker bus. Retry registration on the core thread without reopening
    * the SDR, rather than silently discarding every subsequent IQ block. */
   if (!b->audio_ready && g_get_monotonic_time() >= b->audio_retry_at) {
      b->audio_ready = audio_local_rx_start(b->stream);
      b->audio_retry_at = g_get_monotonic_time() + G_USEC_PER_SEC;
      if (b->audio_ready) {
         Log(LOG_INFO, "local.bridge.audio", "%s: RX source registered on the 16 kHz playback bus", b->stream);
      }
   }

   for (unsigned n = 0; n < 16; n++) {
      rrp_bridge_ipc_message_t m;
      errno = 0;
      int got = rrp_bridge_ipc_recv(b->control, &m);
      int read_errno = errno;

      if (!got) {
         break;
      }

      if (got < 0) {
         if (read_errno) {
            Log(LOG_WARN, "local.bridge", "%s: rrbridge IPC read failed (pid=%ld fd=%d errno=%d: %s)", b->stream, (long)b->pid, b->control, read_errno,
                g_strerror(read_errno));
         } else {
            Log(LOG_WARN, "local.bridge", "%s: rrbridge IPC closed or malformed response (pid=%ld fd=%d)", b->stream, (long)b->pid, b->control);
         }
         /* IPC EOF may precede GChildWatch; bridge_stop clears pid and
          * prevents the child-exit callback from reporting startup errors. */
         bridge_diagnostic_drain(b);
         bridge_diagnostic_emit(b);
         if (!b->ever_online) {
            char notice[512];
            g_snprintf(notice, sizeof(notice), "%s: rrbridge startup IPC closed%s%s. See local.bridge.stdio for details.",
                       b->stream, b->startup_error[0] ? ": " : "", b->startup_error);
            event_emit("client.receiver-directory.failed", NULL, notice);
            ui_print("&local-sdr", "%s", notice);
         } else {
            ui_print("&local-sdr", "%s: rrbridge control channel closed (see client log for details and child exit status)", b->stream);
         }
         bridge_terminal_failure(b,"rrbridge control IPC closed unexpectedly");
         b->timer = 0;
         bridge_stop(b);

         return G_SOURCE_REMOVE;
      }

      if (m.type == RRP_BRIDGE_IPC_CAPABILITIES) {
         bool iq_before = (b->caps.flags & RRP_BRIDGE_RX_IQ) != 0;
         bool iq_after = (m.flags & RRP_BRIDGE_RX_IQ) != 0;
         b->caps = m;
         bridge_publish_ui();
         event_emit("client.local-bridge.capabilities", NULL, NULL);
         if (iq_before != iq_after) {
            /* Port inventory is live capability state. Rebuild the
             * routing snapshot when a receiver gains or loses RF IQ. */
            event_emit("client.audio.route.changed", NULL, NULL);
            Log(LOG_INFO, "local.bridge", "%s: native IQ %s by negotiated bridge capability",
                b->stream, iq_after ? "available" : "unavailable");
         }
      } else if (m.type == RRP_BRIDGE_IPC_RESULT) {
         if (m.request == b->pending) {
            b->pending = 0;

            if (!m.success) {
               Log(LOG_WARN, "local.bridge", "%s [%s] tune rejected: request=%" G_GUINT64_FORMAT " target=%" G_GUINT64_FORMAT " Hz mode=%s (check driver status)",
                   b->stream,b->driver,m.request,b->pending_hz,b->pending_mode);
               ui_print("&local-sdr", "%s: receiver rejected tuning to %" G_GUINT64_FORMAT " Hz %s",
                        b->stream,b->pending_hz,b->pending_mode);
               bridge_publish_ui();
               local_bridge_vfo_changed();
            } else if (!strcmp(b->driver, "kiwi") && b->pending_hz >= 1000 && b->pending_hz <= 30000000) {
               char value[32];
               g_snprintf(value, sizeof(value), "%" G_GUINT64_FORMAT, b->pending_hz);
               rrclient_database_setting_set(KIWI_LAST_FREQUENCY_KEY, value);
               const char *mode = kiwi_valid_mode(b->pending_mode);
               if (mode) {
                  rrclient_database_setting_set(KIWI_LAST_MODE_KEY, mode);
               }
            }

            if (m.success)
               Log(LOG_INFO,"local.bridge","%s [%s] tune acknowledged: request=%" G_GUINT64_FORMAT " target=%" G_GUINT64_FORMAT " Hz mode=%s",
                   b->stream,b->driver,m.request,b->pending_hz,b->pending_mode);
            if (b->queued_tune) {
               uint64_t hz = b->queued_hz;
               char mode[sizeof(b->queued_mode)];
               g_strlcpy(mode, b->queued_mode, sizeof(mode));
               b->queued_tune = false;
               rrclient_local_bridge_tune_vfo((char)('A' + b->slot), hz, mode);
            }
         }
      } else if (m.type == RRP_BRIDGE_IPC_STATE) {
         bool was_online = b->online;
         b->online = m.available != 0;

         if (b->online) {
            bridge_failure_set(b->url,false);
            b->ever_online = true;
            b->frequency_hz = m.frequency_hz;
            g_strlcpy(b->mode, m.mode, sizeof(b->mode));
            kiwi_settings_capture(b);
            if (!was_online) {
               kiwi_settings_restore_controls(b);
            }
         }
         bridge_publish_ui();

         if (b->online) {
            local_bridge_vfo_changed();
         }

         if (!b->online && was_online) {
            /* The helper retries transient upstream failures itself.
             * Release only when it reports terminal retry exhaustion or
             * exits; don't convert the first brief interruption to failure. */
            char *notice = g_strdup_printf("%s: receiver offline; reconnecting", b->stream);
            event_emit("client.receiver-directory.connection", NULL, notice);
            ui_print("&local-sdr", "%s", notice);
            g_free(notice);
         }
         if (b->online != was_online) {
            local_room_refresh();
         }

         if (b->online && !was_online) {
            receiver_directory_record_connection(b->url);
            Log(LOG_INFO, "local.bridge", "Local %s receiver online: %s (RX source=%s)", b->driver, b->url, b->audio_ready ? "registered" : "pending");
            char *description = receiver_directory_display(b->url);
            char *notice = g_strdup_printf("Connected: %s — %s", b->stream, description);
            event_emit("client.receiver-directory.connection", NULL, notice);
            ui_print("&local-sdr", "%s", notice);
            g_free(notice);
            g_free(description);
            event_emit("client.audio.streams.changed", NULL, NULL);
         }
      } else if (m.type == RRP_BRIDGE_IPC_METADATA) {
         /* Connection diagnostics are private IPC status, not catalog metadata.
          * Retire a terminally failed worker so its slot cannot stay wedged. */
         if (memchr(m.metadata_key, 0, sizeof(m.metadata_key)) && memchr(m.metadata_value, 0, sizeof(m.metadata_value))) {
            if (!strcmp(m.metadata_key, "connection.progress")) {
               char *notice = g_strdup_printf("%s: %s", b->stream, m.metadata_value);
               event_emit("client.receiver-directory.connection", NULL, notice);
               Log(LOG_INFO, "local.bridge", "%s", notice);
               g_free(notice);
               continue;
            }
            if (!strcmp(m.metadata_key, "connection.failure")) {
               g_strlcpy(b->connection_error, m.metadata_value, sizeof(b->connection_error));
               char *notice = g_strdup_printf("%s: %s (retrying)", b->stream, b->connection_error);
               Log(LOG_WARN, "local.bridge", "%s", notice);
               event_emit("client.receiver-directory.connection", NULL, notice);
               ui_print("&local-sdr", "%s", notice);
               g_free(notice);
               bridge_publish_ui();
               continue;
            }
            if (!strcmp(m.metadata_key, "connection.terminal")) {
               char *notice = g_strdup_printf("%s: %s%s%s", b->stream, b->connection_error[0] ? b->connection_error : m.metadata_value,
                                              b->connection_error[0] ? " (stopped after 3 failed attempts)" : "", "");
               Log(LOG_WARN, "local.bridge", "%s", notice);
               bridge_terminal_failure(b,notice);
               bridge_stop(b);
               event_emit("client.receiver-directory.failed", NULL, notice);
               ui_print("&local-sdr", "%s", notice);
               g_free(notice);
               return G_SOURCE_REMOVE;
            }
         }
         /* Private subprocess accounting, not receiver inventory fields. */
         if (memchr(m.metadata_key, 0, sizeof(m.metadata_key)) && memchr(m.metadata_value, 0, sizeof(m.metadata_value))) {
            if (!strcmp(m.metadata_key, "_rr_stats")) {
               local_bridge_stats_update(b, m.metadata_value);
            } else {
               bridge_traffic_update(b, m.metadata_key, m.metadata_value);
            }
            b->stats.wire_rx = b->traffic_rx;
            b->stats.wire_tx = b->traffic_tx;
         }
      } else if (m.type == RRP_BRIDGE_IPC_LOG) {
         if (memchr(m.metadata_value, 0, sizeof(m.metadata_value))) {
            /* Preserve the child's original severity in the combined log. */
            const char *line = m.metadata_value;
            logpriority_t level = strstr(line, "@crit]") || strstr(line, "@error]") ? LOG_CRIT :
                                  strstr(line, "@warn]") ? LOG_WARN : LOG_INFO;
            Log(level, "local.bridge", "%s: %s", b->stream, line);
         }
      }
   }

   for (unsigned n = 0; n < 16; n++) {
      struct rrp_bridge_pcm frame;
      int got = rrp_bridge_media_recv(b->media, &frame);

      if (!got) {
         break;
      }

      if (got < 0) {
         ui_print("&local-sdr", "%s: rrbridge media channel closed or failed", b->stream);
         b->timer = 0;
         bridge_stop(b);

         return G_SOURCE_REMOVE;
      }

      if (!b->online || !frame.count) {
         continue;
      }

      /* The HQ graph identity follows the producer's real clock. A change
       * from 48 to 44.1 kHz is a new stream format, not a legacy RX cable.
       * Source IDs stay stable so their independently saved wires survive. */
      uint32_t native_hq_rate =
         rrclient_local_bridge_native_hq_rate(frame.rate);
      if (b->hq_ready && (b->hq_rate != native_hq_rate ||
           !audio_local_rx_status(b->hq_stream, &(rr_audio_stream_status_t){0}))) {
         audio_local_rx_stop(b->hq_stream);
         b->hq_ready = false;
         b->hq_rate = 0;
         event_emit("client.audio.route.changed", NULL, NULL);
      }
      if (native_hq_rate) {
         if (!b->hq_ready) {
            rr_pcm_stream_format_t hq = {
               .sample_rate_hz = native_hq_rate,
               .channels = 1,
               .format = RR_PCM_S16LE
            };
            b->hq_ready = audio_local_rx_start_format(b->hq_stream, &hq);
            if (b->hq_ready) {
               b->hq_rate = native_hq_rate;
               Log(LOG_INFO, "local.bridge.audio",
                   "%s registered at native %u Hz; independent of the 16 kHz SDR source",
                   b->hq_stream, native_hq_rate);
               event_emit("client.audio.route.changed", NULL, NULL);
            }
         }
         if (b->hq_ready) {
            /* Fan out native source samples before the independent legacy
             * 16 kHz decoder/listening resampler. Mixer mute is not loss. */
            audio_local_rx_push(b->hq_stream, frame.samples, frame.count);
         }
      }
      /* Native 16 kHz mono already matches the RX bus. Avoid a second
       * asynchronous DSP process, its pipe backpressure and startup loss. */
      if (frame.rate == 16000) {
         if (b->pcm_started) {
            fwdsp_processor_stop(b->resampler);
            b->pcm_started = false;
         }
         b->rate = frame.rate;
         local_pcm(b->stream, frame.samples, frame.count * sizeof(int16_t), b);
         continue;
      }
      if (!b->pcm_started || b->rate != frame.rate) {
         if (b->pcm_started) {
            fwdsp_processor_stop(b->resampler);
            b->pcm_started = false;
         }
         gint64 current = g_get_monotonic_time();

         if (current < b->resampler_retry_at) {
            continue;
         }
         b->pcm_started = fwdsp_audio_resampler_start(b->resampler, frame.rate, local_pcm, b);
         b->rate = frame.rate;
         b->resampler_retry_at = b->pcm_started ? 0 : current + 5000000;

         if (!b->pcm_started) {
            ui_print("&local-sdr", "%s: PCM resampler failed for input rate %u Hz; retrying", b->stream, frame.rate);
         }
         Log(b->pcm_started ? LOG_INFO : LOG_WARN, "local.bridge", "Local PCM resampler %s (input=%u Hz, output=16000 Hz)%s",
             b->pcm_started ? "started" : "failed", frame.rate, b->pcm_started ? "" : "; retrying in 5 seconds");
      }

      if (b->pcm_started) {
         uint8_t samples[2 * RRP_BRIDGE_MEDIA_SAMPLES];

         for (size_t i = 0; i < frame.count; i++) {
            samples[2 * i] = (uint8_t)frame.samples[i];
            samples[2 * i + 1] = (uint16_t)frame.samples[i] >> 8;
         }

         if (!fwdsp_processor_write(b->resampler, samples, frame.count * 2)) {
            Log(LOG_WARN, "local.bridge", "Local PCM resampler input write failed");
            ui_print("&local-sdr", "%s: PCM resampler input write failed", b->stream);
            fwdsp_processor_stop(b->resampler);
            b->pcm_started = false;
            b->resampler_retry_at = g_get_monotonic_time() + 5000000;
         }
      }
   }

   /* The same per-receiver host-side IQ slice used by rrserver. IQ
    * transport never blocks PCM, spectrum or control. */
   for (unsigned n = 0; n < 64 && b->iq_fd >= 0; n++) {
      rrp_bridge_iq_frame_t frame;
      int got = rrp_bridge_iq_recv(b->iq_fd, &frame);
      if (!got) {
         break;
      }
      if (got < 0) {
         ui_print("&local-sdr", "%s: IQ media channel closed or malformed", b->stream);
         b->timer = 0;
         bridge_stop(b);
         return G_SOURCE_REMOVE;
      }
      if (!b->online || !(b->caps.flags & RRP_BRIDGE_RX_IQ)) {
         continue;
      }
      /* The raw complex stream has its own typed output. Deliver it before
       * demodulator-specific tune validation: decoder blocks may operate
       * even when the host's built-in audio demodulator cannot. */
      if (iq_receiver) {
         iq_receiver(b->stream, &frame, iq_receiver_user);
      }
      if (!rr_bridge_iq_dsp_configure(&b->iq_dsp, frame.rate, frame.center_hz, b->frequency_hz, b->mode)) {
         b->iq_bad++;
         if (!b->iq_demod_warning_reported) {
            Log(LOG_WARN, "local.bridge.audio",
                "%s: VFO=%" G_GUINT64_FORMAT " mode=%s cannot demodulate"
                " IQ center=%" G_GUINT64_FORMAT " rate=%u: adjust VFO",
                b->stream, b->frequency_hz, b->mode, frame.center_hz, frame.rate);
            b->iq_demod_warning_reported = true;
         }
         continue;
      }
      if (b->iq_demod_warning_reported) {
         Log(LOG_INFO, "local.bridge.audio", "%s: IQ demodulation recovered at center=%" G_GUINT64_FORMAT " rate=%u",
             b->stream, frame.center_hz, frame.rate);
         b->iq_demod_warning_reported = false;
      }
      int16_t pcm[RRP_BRIDGE_IQ_SAMPLES];
      size_t frames = rr_bridge_iq_dsp_process(&b->iq_dsp, &frame, pcm, RRP_BRIDGE_IQ_SAMPLES);
      if (frames) {
         b->rate = 16000;
         if (b->audio_ready && audio_local_rx_push(b->stream, pcm, frames)) {
            b->iq_pcm_frames += frames;
         } else {
            b->iq_audio_failures++;
            /* A playback-engine restart removes its old streams.
             * Re-register the SDR on the next core tick, without ever
             * restarting its RF connection or changing saved routing. */
            b->audio_ready = false;
         }
      }
      b->iq_frames++;
   }

   if (b->iq_frames) {
      const gint64 now = g_get_monotonic_time();
      if (!b->iq_report_at) {
         b->iq_report_at = now;
      }
      if (!b->iq_info_at) {
         b->iq_info_at = now;
      }
      if (now - b->iq_report_at >= 10 * G_USEC_PER_SEC) {
         b->iq_report_at = now;
         Log(LOG_DEBUG, "local.bridge.audio",
             "%s: IQ/5m-so-far packets=%" G_GUINT64_FORMAT " decoded PCM=%" G_GUINT64_FORMAT
             " rejected=%" G_GUINT64_FORMAT " speaker-queue failures=%" G_GUINT64_FORMAT,
             b->stream, b->iq_frames, b->iq_pcm_frames, b->iq_bad, b->iq_audio_failures);
      }
      if (now - b->iq_info_at >= 300 * G_USEC_PER_SEC) {
         b->iq_info_at = now;
         Log(LOG_INFO, "local.bridge.audio",
             "%s: IQ/5m packets=%" G_GUINT64_FORMAT " decoded PCM=%" G_GUINT64_FORMAT
             " rejected=%" G_GUINT64_FORMAT " speaker-queue failures=%" G_GUINT64_FORMAT,
             b->stream, b->iq_frames, b->iq_pcm_frames, b->iq_bad, b->iq_audio_failures);
         b->iq_frames = b->iq_pcm_frames = b->iq_bad = b->iq_audio_failures = 0;
      }
   }
   local_bridge_gps_tick(b);

   /* Drain a bounded burst, retaining only its newest RF row for the
    * presentation pipeline. The SDR's acquisition/PCM/decoder paths are
    * unaffected. The viewer redraws at most once per ~100 ms, so emitting
    * every pending row to GTK can starve input handling on slower machines. */
   rr_bridge_spectrum_row latest_rf_row = {0};
   bool latest_rf_valid = false;
   for (unsigned i = 0; i < 4 && b->spectrum >= 0; i++) {
      rr_bridge_spectrum_row row;
      int received = rr_bridge_spectrum_recv(b->spectrum, &row);
      if (received == 0) {
         break;
      }
      if (received < 0) {
         int saved_errno = errno;
         Log(LOG_WARN, "local.bridge.rf", "%s spectrum IPC closed, malformed or failed: errno=%d (%s)", b->stream, saved_errno,
             saved_errno ? g_strerror(saved_errno) : "invalid/short spectrum row");
         ui_print("&local-sdr", "%s: waterfall channel closed or failed", b->stream);
         close(b->spectrum);
         b->spectrum = -1;
         break;
      }
      b->rf_rows_received++;
      if (b->rf_stalled) {
         Log(LOG_INFO, "local.bridge.rf", "%s RF spectrum IPC recovered (valid rows arriving)", b->stream);
         b->rf_stalled = false;
      }
      latest_rf_row = row;
      latest_rf_valid = true;
   }
   /* At most 20 presentation rows/s per VFO, measured by a monotonic
    * clock. This limits cross-thread GTK event-bus traffic; RF audio stays
    * on its separate unthrottled stream. */
   if (latest_rf_valid) {
      gint64 now = g_get_monotonic_time();
      if (!b->rf_ui_last_emit || now - b->rf_ui_last_emit >= 50000) {
         rr_bridge_spectrum_event tagged = {.vfo = (char)('A' + b->slot), .row = latest_rf_row};
         rr_event_message_t message = {.name = RR_BRIDGE_SPECTRUM_EVENT, .payload = &tagged, .length = sizeof(tagged)};
         event_emit_message(&message);
         b->rf_rows_published++;
         b->rf_ui_last_emit = now;
      }
   }

   /* A spectrum producer can fail without breaking control or RX audio. Log at most once per 10 seconds and only while an RF-capable local bridge is online;
    * distinguish no incoming IPC from VFO filtering. */
   if (b->online && (b->caps.flags & RRP_BRIDGE_WATERFALL)) {
      gint64 current = g_get_monotonic_time();

      if (!b->rf_report_at || current - b->rf_report_at >= 10000000) {
         if (!b->rf_rows_received && !b->rf_stalled) {
            b->rf_stalled = true;
            Log(LOG_WARN, "local.bridge.rf", "%s RF waterfall has no spectrum IPC rows after 10s (socket=%s, active-vfo=%c); check bridge W/F receive/send counters",
                b->stream, b->spectrum >= 0 ? "open" : "closed", rrclient_room_active_vfo("&local-sdr"));
         }
         Log(LOG_DEBUG, "local.bridge.rf", "%s RF/10s received=%llu published=%llu active-vfo=%c socket=%s", b->stream, (unsigned long long)b->rf_rows_received,
             (unsigned long long)b->rf_rows_published, rrclient_room_active_vfo("&local-sdr"), b->spectrum >= 0 ? "open" : "closed");
         b->rf_report_at = current;
         b->rf_rows_received = b->rf_rows_published = 0;
      }
   }

   return G_SOURCE_CONTINUE;
}

bool rrclient_local_bridge_connect_driver(const char *url, const char *driver) {
   if (!driver || !*driver) {
      driver = "kiwi";
   }

   if (strlen(driver) >= sizeof(((bridge_instance *)0)->driver) || strspn(driver, "abcdefghijklmnopqrstuvwxyz0123456789_-") != strlen(driver)) {
      return local_bridge_start_failed(driver, "Invalid SDR driver identifier");
   }

   if (!url || !*url) {
      return local_bridge_start_failed(driver, "Missing SDR URL");
   }
   gint64 cooldown=rrclient_local_bridge_ui_unreachable_until(url);
   if (cooldown) {
      gint64 remaining=(cooldown-g_get_monotonic_time()+G_USEC_PER_SEC-1)/G_USEC_PER_SEC;
      Log(LOG_WARN,"local.bridge.lifecycle",
          "driver=%s endpoint=%s UNREACHABLE; connection suppressed for %lld more seconds",
          driver,url,(long long)MAX((gint64)1,remaining));
      return false;
   }

   /* Enforce published API opt-out even for direct /sdr commands,
    * local connections and manually supplied receiver URLs. */
   const receiver_directory_entry_t *published = receiver_directory_find_url(url);
   /* An SDR List browser-only row has unknown native capability, not an
    * explicit Kiwi ext_api=0 operator denial. Permit only an operator-chosen
    * Kiwi compatibility attempt for identified Web-888/PhantomSDR stations;
    * genuine KiwiSDR ext_api=0 opt-outs remain hard-blocked. */
   bool compatible_try = published && !g_strcmp0(published->driver, "sdrlist") &&
      !g_strcmp0(driver, "kiwi") && published->description &&
      (g_strrstr(published->description, "Web-888") || g_strrstr(published->description, "PhantomSDR"));
   if (receiver_directory_entry_web_only(published) && !compatible_try) {
      return local_bridge_start_failed(driver, "Receiver is web-only (ext_api=0); API connections are not permitted");
   }
   if (compatible_try)
      Log(LOG_INFO, "local.bridge", "Operator requested Kiwi compatibility for SDR List station %s", url);

   if (rrclient_local_bridge_connected(url)) {
      return true;
   }
   /* GUri rejects underscores in URI schemes; retain rtl_tcp:// in the
    * directory but parse through an RFC-compliant temporary alias. */
   char *parsed_url = g_str_has_prefix(url, "rtl_tcp://") ? g_strconcat("rtl-tcp://", url + 10, NULL) : NULL;
   GUri *uri = g_uri_parse(parsed_url ? parsed_url : url, G_URI_FLAGS_NONE, NULL);
   g_free(parsed_url);

   if (!uri) {
      return local_bridge_start_failed(driver, "Malformed SDR URL (expected scheme://host[:port])");
   }
   const char *scheme = g_uri_get_scheme(uri), *host = g_uri_get_host(uri);
   int port = g_uri_get_port(uri);
   bool tls = scheme && !g_ascii_strcasecmp(scheme, "https");
   bool rtl = !strcmp(driver, "rtl_tcp");
   bool spy = !strcmp(driver, "spyserver");
   bool valid = scheme &&
                (rtl   ? !g_ascii_strcasecmp(scheme, "rtl-tcp")
                 : spy ? !g_ascii_strcasecmp(scheme, "spyserver")
                       : (!g_ascii_strcasecmp(scheme, "http") || !g_ascii_strcasecmp(scheme, "https"))) &&
                host && *host && strspn(host, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-") == strlen(host) && !g_uri_get_userinfo(uri) &&
                !g_uri_get_query(uri) && !g_uri_get_fragment(uri) && (!g_uri_get_path(uri) || !*g_uri_get_path(uri) || !strcmp(g_uri_get_path(uri), "/"));

   if (!valid) {
      g_uri_unref(uri);
      return local_bridge_start_failed(driver, "SDR URL/driver mismatch or unsupported URL authority, query or path");
   }

   if (port <= 0) {
      port = rtl ? 1234 : spy ? 5555 : tls ? 443 : 80;
   }
   /* When a developer runs bin/rrclient, use bin/rrbridge from the
    * same build before an older installed worker. Mixed binaries and driver
    * modules can fail ABI negotiation before the first Kiwi packet. */
   char *program = NULL;
   char *client_exe = g_file_read_link("/proc/self/exe", NULL);
   if (client_exe) {
      char *client_dir = g_path_get_dirname(client_exe);
      char *sibling = g_build_filename(client_dir, "rrbridge", NULL);
      char *driver_file = g_strdup_printf("rrbridge-%s.so", driver);
      char *module = g_build_filename(client_dir, driver_file, NULL);
      if (g_str_has_suffix(client_dir, "/bin") && !g_str_has_prefix(client_dir, "/usr/") &&
          !g_str_has_prefix(client_dir, "/opt/") && g_file_test(sibling, G_FILE_TEST_IS_EXECUTABLE) &&
          g_file_test(module, G_FILE_TEST_IS_REGULAR)) {
         program = g_strdup(sibling);
      }
      g_free(module);
      g_free(driver_file);
      g_free(sibling);
      g_free(client_dir);
      g_free(client_exe);
   }
   if (!program) {
      program = g_build_filename(RR_LIBEXECDIR, "rrbridge", NULL);
   }

   if (!g_file_test(program, G_FILE_TEST_IS_EXECUTABLE)) {
      g_clear_pointer(&program, g_free);
      /* Running from the source tree should work without installing the
       * server package first. Do not silently spawn a shell here. */
      program = g_build_filename(".", "bin", "rrbridge", NULL);
      if (!g_file_test(program, G_FILE_TEST_IS_EXECUTABLE)) {
         g_clear_pointer(&program, g_free);
         program = g_find_program_in_path("rrbridge");
      }
   }

   if (!program) {
      g_uri_unref(uri);
      return local_bridge_start_failed(driver, "rrbridge executable is missing; install rustyrig-rrbridge");
   }
   unsigned slot = 0;
   while (slot < G_N_ELEMENTS(bridges) && bridges[slot]) {
      slot++;
   }

   if (slot == G_N_ELEMENTS(bridges)) {
      g_free(program);
      g_uri_unref(uri);
      return local_bridge_start_failed(driver, "All 26 local SDR slots are occupied");
   }
   bridge_instance *b = g_new0(bridge_instance, 1);
   b->slot = slot;
   g_strlcpy(b->driver, driver, sizeof(b->driver));
   b->control = b->media = b->spectrum = b->iq_fd = b->diagnostic_fd = -1;
   b->process = (subproc_t)SUBPROC_INIT;
   g_snprintf(b->stream, sizeof(b->stream), "local.sdr.%c", 'A' + slot);
   g_snprintf(b->hq_stream, sizeof(b->hq_stream), "local.sdr.%c.hq", 'A' + slot);
   g_snprintf(b->resampler, sizeof(b->resampler), "proc.local.sdr.%c", 'A' + slot);
   bridges[slot] = b;
   char *config = NULL;
   int tmp = g_file_open_tmp("rustyrig-local-bridge-XXXXXX", &config, NULL);

   if (tmp < 0) {
      g_free(program);
      g_uri_unref(uri);
      bridge_stop(b);
      g_free(b);

      return false;
   }
   close(tmp);
   kiwi_session_settings_t *prior = !strcmp(driver, "kiwi") ? kiwi_settings_for(url, FALSE) : NULL;
   uint64_t start_hz = prior && prior->hz ? prior->hz : bridge_plugin_initial_frequency(driver);
   const char *start_mode = prior && *prior->mode ? prior->mode : bridge_plugin_initial_mode(driver);
   /* A new HF receiver can start at the currently monitored frequency
    * without retuning the existing receiver. Do not copy FM broadcast
    * or unsupported demodulation settings into an HF receiver. */
   bridge_instance *active = bridge_active();
   if (!strcmp(driver, "ubersdr") && active && active != b && active->online &&
       active->frequency_hz >= 10000 && active->frequency_hz <= 60000000) {
      static const char *const modes[] = {"USB", "LSB", "AM", "SAM", "FM", "NFM", "CW", "CWN", "CWU", "CWL"};
      for (size_t i = 0; i < G_N_ELEMENTS(modes); i++) {
         if (!g_ascii_strcasecmp(active->mode, modes[i])) {
            start_hz = active->frequency_hz;
            start_mode = modes[i];
            break;
         }
      }
   }
   Log(LOG_INFO, "local.bridge.lifecycle", "%s driver=%s requested initial frequency=%" G_GUINT64_FORMAT " mode=%s",
       b->stream, driver, start_hz, start_mode);
   const receiver_directory_entry_t *manual_entry = receiver_directory_find_url(url);
   const char *lookup_url = manual_entry ? manual_entry->url : url;
   const char *password = !strcmp(driver, "kiwi") ? receiver_directory_manual_password(lookup_url) : NULL;
   const char *username = !strcmp(driver, "kiwi") ? receiver_directory_manual_username(lookup_url) : NULL;
   /* Temporary configuration is mode 0600 and unlinked on bridge stop.
    * Keep the password out of the public directory and CLI arguments. */
   char *text = g_strdup_printf("[bridge]\nmodules = auto\n[bridge:local]\ndriver=%s\nhost=%s\nport=%d\nsecure=%s\nwaterfall=true\nfrequency=%" G_GUINT64_FORMAT
                                "\nmode=%s\n",
                                driver, host, port, tls ? "true" : "false", start_hz, start_mode);
   /* Saved SOCKS selection applies to local SDR bridges only; it is
    * never confused with the distinct "use rrserver as rrbridge" mode.
    * If a selected profile vanished, refuse the connection rather than
    * silently connecting directly and leaking the destination. */
   char *proxy_name=rrclient_database_setting_get("receiver-directory.proxy.connections");
   if (proxy_name && strcmp(proxy_name,"@none")) {
      char *proxy_url=rrclient_database_proxy_url(proxy_name);
      if (!proxy_url || strlen(proxy_url)>512 ||
          (!g_str_has_prefix(proxy_url,"socks5://") && !g_str_has_prefix(proxy_url,"socks5h://")) ||
          strpbrk(proxy_url,"\r\n")) {
         g_free(proxy_url);
         g_free(proxy_name);
         g_free(text);
         g_unlink(config);
         g_free(config);
         g_free(program);
         g_uri_unref(uri);
         bridge_stop(b);
         g_free(b);
         return local_bridge_start_failed(driver,"SDR connection proxy is missing or invalid; direct connection blocked");
      }
      if (strcmp(driver,"kiwi") && strcmp(driver,"openwebrx") && strcmp(driver,"fmdx") && strcmp(driver,"novasdr") && strcmp(driver,"ubersdr")) {
         g_free(proxy_url);
         g_free(proxy_name);
         g_free(text);
         g_unlink(config);
         g_free(config);
         g_free(program);
         g_uri_unref(uri);
         bridge_stop(b);
         g_free(b);
         return local_bridge_start_failed(driver,"Selected SOCKS proxy supports Kiwi/OpenWebRX only; direct connection blocked");
      }
      char *extra=g_strdup_printf("proxy=%s\n",proxy_url);
      char *combined=g_strconcat(text,extra,NULL);
      g_free(text); g_free(extra); g_free(proxy_url);
      text=combined;
   }
   g_free(proxy_name);
   if (password && *password) {
      char *extra = g_strdup_printf("password=%s\n", password);
      char *combined = g_strconcat(text, extra, NULL);
      g_free(text);
      g_free(extra);
      text = combined;
   }
   if (username && *username) {
      char *extra = g_strdup_printf("username=%s\n", username);
      char *combined = g_strconcat(text, extra, NULL);
      g_free(text);
      g_free(extra);
      text = combined;
   }
   if (!strcmp(driver, "openwebrx") && manual_entry && manual_entry->profile && *manual_entry->profile &&
       strspn(manual_entry->profile, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-|.") == strlen(manual_entry->profile)) {
      char *extra = g_strdup_printf("profile=%s\n", manual_entry->profile);
      char *combined = g_strconcat(text, extra, NULL);
      g_free(text);
      g_free(extra);
      text = combined;
   }
   bool written = g_file_set_contents(config, text, -1, NULL);
   g_free(text);
   g_uri_unref(uri);

   if (!written) {
      g_unlink(config);
      g_free(config);
      g_free(program);
      bridge_stop(b);
      g_free(b);

      return false;
   }
   int control[2], media[2], spectrum[2], iq[2];

   if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, control)) {
      g_unlink(config);
      g_free(config);
      g_free(program);
      bridge_stop(b);
      g_free(b);

      return false;
   }

   if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, media)) {
      close(control[0]);
      close(control[1]);
      g_unlink(config);
      g_free(config);
      g_free(program);
      bridge_stop(b);
      g_free(b);

      return false;
   }

   if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, spectrum)) {
      close(control[0]);
      close(control[1]);
      close(media[0]);
      close(media[1]);
      g_unlink(config);
      g_free(config);
      g_free(program);
      bridge_stop(b);
      g_free(b);

      return false;
   }
   if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, iq)) {
      close(control[0]);
      close(control[1]);
      close(media[0]);
      close(media[1]);
      close(spectrum[0]);
      close(spectrum[1]);
      close(iq[0]);
      close(iq[1]);
      g_unlink(config);
      g_free(config);
      g_free(program);
      bridge_stop(b);
      g_free(b);
      return false;
   }
   int iq_buffer = 262144;
   setsockopt(iq[1], SOL_SOCKET, SO_SNDBUF, &iq_buffer, sizeof(iq_buffer));
   int diagnostic[2];
   if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, diagnostic) < 0) {
      close(control[0]);
      close(control[1]);
      close(media[0]);
      close(media[1]);
      close(spectrum[0]);
      close(spectrum[1]);
      close(iq[0]);
      close(iq[1]);
      g_unlink(config);
      g_free(config);
      g_free(program);
      bridge_stop(b);
      g_free(b);
      return false;
   }
   int flags = fcntl(diagnostic[0], F_GETFL, 0);
   if (flags < 0 || fcntl(diagnostic[0], F_SETFL, flags | O_NONBLOCK) < 0) {
      close(diagnostic[0]);
      close(diagnostic[1]);
      close(control[0]);
      close(control[1]);
      close(media[0]);
      close(media[1]);
      close(spectrum[0]);
      close(spectrum[1]);
      g_unlink(config);
      g_free(config);
      g_free(program);
      bridge_stop(b);
      g_free(b);
      return false;
   }
   b->diagnostic_fd = diagnostic[0];
   const char *const argv[] = {program, "--config", config, "--bridge", "local", NULL};
   subproc_fd_t mappings[] = {{control[1], RRP_BRIDGE_IPC_FD}, {media[1], RRP_BRIDGE_MEDIA_FD}, {spectrum[1], RR_BRIDGE_SPECTRUM_FD},
                              {iq[1], RRP_BRIDGE_IQ_FD},       {diagnostic[1], STDOUT_FILENO},  {diagnostic[1], STDERR_FILENO}};
   int closes[] = {control[0], media[0], spectrum[0], iq[0], control[1], media[1], spectrum[1], iq[1], diagnostic[0], diagnostic[1]};
   const char *profile = cfg_get("scheduler.rrbridge.profile");

   if (!profile || !*profile) {
      profile = "normal";
   }
   bool spawned = subproc_spawn_fds_profile(&b->process, program, argv, mappings, G_N_ELEMENTS(mappings), closes, G_N_ELEMENTS(closes), profile);
   close(control[1]);
   close(media[1]);
   close(spectrum[1]);
   close(iq[1]);
   close(diagnostic[1]);
   g_free(program);

   if (!spawned) {
      int saved_errno = errno;
      close(b->diagnostic_fd);
      b->diagnostic_fd = -1;
      close(control[0]);
      close(media[0]);
      close(spectrum[0]);
      close(iq[0]);
      g_unlink(config);
      g_free(config);
      bridge_stop(b);
      g_free(b);
      char reason[256];
      g_snprintf(reason, sizeof(reason), "Could not spawn rrbridge: %s", saved_errno ? g_strerror(saved_errno) : "subprocess creation failed");
      return local_bridge_start_failed(driver, reason);
   }
   pid_t pid = b->process.pid;
   fcntl(control[0], F_SETFL, fcntl(control[0], F_GETFL) | O_NONBLOCK);
   fcntl(media[0], F_SETFL, fcntl(media[0], F_GETFL) | O_NONBLOCK);
   fcntl(spectrum[0], F_SETFL, fcntl(spectrum[0], F_GETFL) | O_NONBLOCK);
   fcntl(iq[0], F_SETFL, fcntl(iq[0], F_GETFL) | O_NONBLOCK);
   b->control = control[0];
   b->media = media[0];
   b->spectrum = spectrum[0];
   b->iq_fd = iq[0];
   b->pid = pid;
   b->connect_started_us = g_get_monotonic_time();
   b->url = g_strdup(url);
   bridge_failure_set(url,false); /* Expired cooldown is safe to clear. */
   /* Resolve only valid directory locators. No fabricated position for a receiver whose directory entry has no grid square. */
   const receiver_directory_entry_t *directory = receiver_directory_find_url(url);
   rr_location_t location;

   if (directory && directory->grid && rr_location_resolve(NULL, directory->grid, &location)) {
      b->approximate_location = true;
      b->latitude_e7 = (int32_t)llround(location.latitude * 10000000.0);
      b->longitude_e7 = (int32_t)llround(location.longitude * 10000000.0);
      g_strlcpy(b->location_grid, directory->grid, sizeof(b->location_grid));
      Log(LOG_INFO, "local.bridge.gps", "%s: approximate location from %s: %.5f, %.5f", b->stream, b->location_grid, location.latitude, location.longitude);
   }
   bridge_publish_ui();
   b->config = config;
   b->audio_ready = audio_local_rx_start(b->stream);
   if (!b->audio_ready) {
      Log(LOG_WARN, "local.bridge.audio", "%s: 16 kHz RX mixer not ready; retrying registration as audio starts", b->stream);
   }
   GSource *watch = g_child_watch_source_new(pid);
   g_source_set_callback(watch, (GSourceFunc)local_child_exited, b, NULL);
   g_source_attach(watch, rrclient_core_context());
   g_source_unref(watch);
   b->timer = bridge_core_timer(10, poll_local, b);
   /* Do not replace a working VFO with a merely spawned receiver.
    * local_room_refresh selects a live slot when the first receiver
    * comes online or the previously selected receiver disappears. */
   local_bridge_vfo_changed();
   char *description = receiver_directory_display(url);
   /* A historical last_connected timestamp is not an active retry. Each
    * user-initiated attachment starts with Connecting. */
   char *status = g_strdup_printf("Connecting to %s [%s]", description, driver);
   g_free(description);
   event_emit("client.receiver-directory.connection", NULL, status);
   ui_print("&local-sdr", "%s", status);
   /* TUI presents an interactive local RX VFO panel on this existing tab. */
   extern void rrclient_tui_local_sdr_open(void) __attribute__((weak));

   if (rrclient_tui_local_sdr_open) {
      rrclient_tui_local_sdr_open();
   }
   g_free(status);
   Log(LOG_INFO, "local.bridge.lifecycle",
       "%s driver=%s launch succeeded pid=%ld endpoint=%s RX-source=%s; awaiting plugin handshake and stream",
       b->stream,driver,(long)pid,url,b->audio_ready?"registered":"pending");

   return true;
}

bool rrclient_local_bridge_connect(const char *url) {
   return rrclient_local_bridge_connect_driver(url, "kiwi");
}

/* A public rrr://tune-in link is RX-only. We prefer an already connected
 * Kiwi and use the same accessible/disconnected reservoir selection used by
 * the directory's Random SDR action when none is running. The request waits
 * for an actual bridge STATE before applying mode + frequency. */
static struct {
   uint64_t hz;
   char mode[16];
   char *url;
   gint64 expires;
   GSource *timer;
} uri_tune;
static gboolean uri_tune_tick(gpointer unused) {
   (void)unused;
   bridge_instance *target = NULL;
   for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
      bridge_instance *b = bridges[i];
      if (b && !strcmp(b->driver, "kiwi") && b->url && uri_tune.url && !strcmp(b->url, uri_tune.url)) {
         target = b;
         break;
      }
   }
   if (target && target->online && target->frequency_hz && (target->caps.flags & RRP_BRIDGE_RX)) {
      bool ok = rrclient_local_bridge_tune_vfo((char)('A' + target->slot), uri_tune.hz, uri_tune.mode);
      ui_print("&local-sdr", ok ? "rrr:// tuning KiwiSDR to %" G_GUINT64_FORMAT " Hz %s" : "rrr:// KiwiSDR rejected %" G_GUINT64_FORMAT " Hz %s", uri_tune.hz,
               uri_tune.mode);
      g_clear_pointer(&uri_tune.url, g_free);
      uri_tune.timer = NULL;
      return G_SOURCE_REMOVE;
   }
   if (g_get_monotonic_time() >= uri_tune.expires) {
      ui_print("&local-sdr", "rrr:// Kiwi receiver did not become ready; tune expired");
      g_clear_pointer(&uri_tune.url, g_free);
      uri_tune.timer = NULL;
      return G_SOURCE_REMOVE;
   }
   return G_SOURCE_CONTINUE;
}
bool rrclient_local_bridge_kiwi_tune_or_random(uint64_t hz, const char *mode) {
   if (hz < 1000 || hz > 30000000 || !kiwi_valid_mode(mode)) {
      return false;
   }
   bridge_instance *target = NULL;
   /* Keep the current Kiwi if the active local VFO is one. */
   unsigned selected = (unsigned)(rrclient_room_active_vfo("&local-sdr") - 'A');
   if (selected < G_N_ELEMENTS(bridges) && bridges[selected] && !strcmp(bridges[selected]->driver, "kiwi") && bridges[selected]->online) {
      target = bridges[selected];
   }
   if (!target) {
      for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
         if (bridges[i] && !strcmp(bridges[i]->driver, "kiwi") && bridges[i]->online) {
            target = bridges[i];
            break;
         }
      }
   }
   if (!target) {
      for (unsigned i = 0; i < G_N_ELEMENTS(bridges); i++) {
         if (bridges[i] && !strcmp(bridges[i]->driver, "kiwi")) {
            target = bridges[i];
            break;
         }
      }
   }
   gchar *picked = NULL;
   if (target) {
      picked = g_strdup(target->url);
   } else {
      /* Reservoir sampling without allocating a full candidate array.
       * Cache-only (no directory HTTP refresh or external program). */
      guint count = 0;
      for (size_t i = 0; i < receiver_directory_count(); i++) {
         const receiver_directory_entry_t *r = receiver_directory_receiver(i);
         if (!r || !r->url || !r->driver || g_ascii_strcasecmp(r->driver, "kiwi") || !receiver_directory_entry_accessible(r) || (r->low_hz && hz < r->low_hz) ||
             (r->high_hz && hz > r->high_hz) || rrclient_local_bridge_connected(r->url)) {
            continue;
         }
         if (g_random_int_range(0, ++count) == 0) {
            g_free(picked);
            picked = g_strdup(r->url);
         }
      }
      if (!picked) {
         ui_print("&local-sdr", "rrr:// no accessible KiwiSDR in the cached directory");
         return false;
      }
   }
   if (!target && !rrclient_local_bridge_connect_driver(picked, "kiwi")) {
      ui_print("&local-sdr", "rrr:// failed to start random KiwiSDR bridge");
      g_free(picked);
      return false;
   }
   g_free(uri_tune.url);
   uri_tune.url = picked;
   uri_tune.hz = hz;
   g_strlcpy(uri_tune.mode, kiwi_valid_mode(mode), sizeof(uri_tune.mode));
   uri_tune.expires = g_get_monotonic_time() + 30 * G_USEC_PER_SEC;
   if (!uri_tune.timer) {
      uri_tune.timer = g_timeout_source_new(100);
      g_source_set_callback(uri_tune.timer, uri_tune_tick, NULL, NULL);
      g_source_attach(uri_tune.timer, rrclient_core_context());
      g_source_unref(uri_tune.timer);
   }
   return true;
}
