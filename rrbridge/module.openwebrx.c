// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// OpenWebRX / OpenWebRX+ native WebSocket receiver driver.
// An OpenWebRX profile has a shared center frequency; this driver tunes only
// inside the current profile instead of retuning the operator's SDR.
#include <librrprotocol/bridge.sdr.h>
#include <rrbridge/spectrum.row.h>
#include <librustyaxe/core.h>
#include <librustyaxe/json.h>
#include <librustyaxe/module.h>
#include <librustyaxe/transport.wss.h>
#include <librustyaxe/transport.h>
#include <stdint.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <math.h>

#define OWRX_RATE 12000u
#define OWRX_MAX_FRAME 262144u
#define OWRX_QUEUE 32768u
#define OWRX_RETRY_MAX 5u

static const int ima_steps[89] = {7,    8,    9,    10,   11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,    31,    34,   37,
                                  41,   45,   50,   55,   60,    66,    73,    80,    88,    97,    107,   118,   130,   143,   157,   173,   190,  209,
                                  230,  253,  279,  307,  337,   371,   408,   449,   494,   544,   598,   658,   724,   796,   876,   963,   1060, 1166,
                                  1282, 1411, 1552, 1707, 1878,  2066,  2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894, 6484,
                                  7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
static const int ima_index[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};
typedef struct {
   int predictor, index, step, phase;
   unsigned sync, count, sync_bytes;
   uint8_t sync_state[4];
} owrx_adpcm;

struct owrx_receiver {
   rrp_sdr_host_t host;
   rr_transport_t *ws;
   char url[640], mode[16], wanted_mode[16], profile[160];
   bool started, handshake, configured, dsp_started, online, stopped, failed;
   bool compressed_audio, compressed_fft, fft_enabled, terminal_reported;
   uint64_t center, span, hz, wanted_hz, request, deadline, retry;
   uint64_t traffic_rx, traffic_tx, last_rx, last_tx, reported;
   uint32_t rows;
   unsigned attempts, fft_size;
   uint64_t last_audio, last_fft;
   owrx_adpcm audio;
};

static const char *setting(struct owrx_receiver *r, const char *name) {
   return r->host.setting ? r->host.setting(r->host.user, name) : NULL;
}
static void status(struct owrx_receiver *r, const char *message) {
   if (r->host.status) {
      r->host.status(r->host.user, message);
   }
}
static uint64_t tick(void) {
   return mono_us();
}

static void adpcm_reset(owrx_adpcm *d) {
   memset(d, 0, sizeof(*d));
}
static int16_t adpcm_sample(owrx_adpcm *d, unsigned nibble) {
   nibble &= 15u;
   d->index += ima_index[nibble];
   if (d->index < 0) {
      d->index = 0;
   }
   if (d->index > 88) {
      d->index = 88;
   }
   int step = d->step;
   int delta = step >> 3;
   if (nibble & 1u) {
      delta += step >> 2;
   }
   if (nibble & 2u) {
      delta += step >> 1;
   }
   if (nibble & 4u) {
      delta += step;
   }
   if (nibble & 8u) {
      delta = -delta;
   }
   d->predictor += delta;
   if (d->predictor > 32767) {
      d->predictor = 32767;
   }
   if (d->predictor < -32768) {
      d->predictor = -32768;
   }
   d->step = ima_steps[d->index];
   return (int16_t)d->predictor;
}
/* Audio ADPCM has periodic "SYNC" + 16-bit index/predictor state.
 * Keep parser state across WebSocket messages; don't output sync bytes. */
static size_t adpcm_audio(owrx_adpcm *d, const uint8_t *src, size_t len, int16_t *dst, size_t capacity) {
   static const uint8_t syncword[] = {'S', 'Y', 'N', 'C'};
   size_t out = 0;
   for (size_t i = 0; i < len; i++) {
      uint8_t byte = src[i];
      if (d->phase == 0) {
         if (byte == syncword[d->sync]) {
            d->sync++;
         } else {
            d->sync = (byte == syncword[0]) ? 1u : 0u;
         }
         if (d->sync == 4u) {
            d->sync = 0;
            d->sync_bytes = 0;
            d->phase = 1;
         }
      } else if (d->phase == 1) {
         d->sync_state[d->sync_bytes++] = byte;
         if (d->sync_bytes == 4u) {
            d->index = (int16_t)((uint16_t)d->sync_state[0] | ((uint16_t)d->sync_state[1] << 8));
            d->predictor = (int16_t)((uint16_t)d->sync_state[2] | ((uint16_t)d->sync_state[3] << 8));
            if (d->index < 0) {
               d->index = 0;
            }
            if (d->index > 88) {
               d->index = 88;
            }
            d->count = 1001u;
            d->phase = 2;
         }
      } else {
         if (out + 2 > capacity) {
            break;
         }
         dst[out++] = adpcm_sample(d, byte & 15u);
         dst[out++] = adpcm_sample(d, byte >> 4);
         if (--d->count == 0) {
            d->phase = 0;
            d->sync = 0;
         }
      }
   }
   return out;
}
static bool ws_send(struct owrx_receiver *r, const char *msg) {
   return r->ws && rr_transport_state(r->ws) == RR_TRANSPORT_OPEN && rr_transport_queued_bytes(r->ws) < OWRX_QUEUE &&
          rr_transport_send_message(r->ws, msg, strlen(msg)) == RR_TRANSPORT_OK;
}
static void fail(struct owrx_receiver *r, const char *reason) {
   if (r->failed) {
      return;
   }
   r->failed = true;
   status(r, reason);
   if (r->request && r->host.complete) {
      r->host.complete(r->host.user, r->request, false);
   }
   r->request = 0;
   if (r->online && r->host.state) {
      r->host.state(r->host.user, false, 0, NULL);
   }
   r->online = false;
   if (r->ws) {
      rr_transport_close(r->ws);
   }
}
static bool mode_name(const char *input, char *out, size_t capacity) {
   const char *mode = NULL;
   if (!input) {
      return false;
   }
   if (!strcasecmp(input, "USB")) {
      mode = "usb";
   } else if (!strcasecmp(input, "LSB")) {
      mode = "lsb";
   } else if (!strcasecmp(input, "AM")) {
      mode = "am";
   } else if (!strcasecmp(input, "FM") || !strcasecmp(input, "NFM")) {
      mode = "nfm";
   } else if (!strcasecmp(input, "WFM")) {
      mode = "wfm";
   } else if (!strcasecmp(input, "CW")) {
      mode = "cw";
   } else {
      return false;
   }
   return snprintf(out, capacity, "%s", mode) > 0 && strlen(mode) < capacity;
}
static bool in_profile(const struct owrx_receiver *r, uint64_t hz) {
   if (!r->span || !r->center) {
      return false;
   }
   uint64_t half = r->span / 2u;
   uint64_t low = r->center > half ? r->center - half : 0u;
   uint64_t high = r->center > UINT64_MAX - half ? UINT64_MAX : r->center + half;
   return hz >= low && hz <= high;
}
static bool send_tune(struct owrx_receiver *r, uint64_t hz, const char *mode) {
   char mod[16], message[256];
   if (!mode_name(mode, mod, sizeof(mod)) || !in_profile(r, hz)) {
      return false;
   }
   int low = 300, high = 2700;
   if (!strcmp(mod, "lsb")) {
      low = -2700;
      high = -300;
   } else if (!strcmp(mod, "am")) {
      low = -4900;
      high = 4900;
   } else if (!strcmp(mod, "cw")) {
      low = 300;
      high = 700;
   } else if (!strcmp(mod, "nfm")) {
      low = -6250;
      high = 6250;
   } else if (!strcmp(mod, "wfm")) {
      low = -75000;
      high = 75000;
   }
   int64_t offset = (int64_t)hz - (int64_t)r->center;
   int n = snprintf(message, sizeof(message),
                    "{\"type\":\"dspcontrol\",\"params\":{\"offset_freq\":%" PRId64 ",\"mod\":\"%s\",\"low_cut\":%d,\"high_cut\":%d}}", offset, mod, low, high);
   return n > 0 && (size_t)n < sizeof(message) && ws_send(r, message);
}
static void report_state(struct owrx_receiver *r) {
   if (!r->online || !r->host.state) {
      return;
   }
   r->host.state(r->host.user, true, r->hz, r->mode);
}
static bool message_config(struct owrx_receiver *r, dict *d) {
   const char *t = dict_get(d, "value.audio_compression", NULL);
   if (t) {
      r->compressed_audio = !strcmp(t, "adpcm");
   }
   t = dict_get(d, "value.fft_compression", NULL);
   if (t) {
      r->compressed_fft = !strcmp(t, "adpcm");
   }
   uint64_t center = dict_get_llong(d, "value.center_freq", 0);
   uint64_t span = dict_get_llong(d, "value.samp_rate", 0);
   if (center && span && span <= 1000000000u) {
      r->center = center;
      r->span = span;
      r->configured = true;
   }
   if (!r->configured) {
      return true;
   }
   if (!r->handshake) {
      return true;
   }
   if (!r->wanted_hz || !in_profile(r, r->wanted_hz)) {
      int64_t offset = dict_get_llong(d, "value.start_offset_freq", 0);
      if (offset < 0 && (uint64_t)(-offset) > r->center) {
         offset = 0;
      }
      r->wanted_hz = (uint64_t)((int64_t)r->center + offset);
      if (!in_profile(r, r->wanted_hz)) {
         r->wanted_hz = r->center;
      }
   }
   if (!r->wanted_mode[0]) {
      t = dict_get(d, "value.start_mod", "usb");
      snprintf(r->wanted_mode, sizeof(r->wanted_mode), "%s", t ? t : "usb");
   }
   if (!r->started) {
      return true;
   }
   if (!r->dsp_started) {
      if (!ws_send(r, "{\"type\":\"dspcontrol\",\"action\":\"start\"}")) {
         return false;
      }
      r->dsp_started = true;
   }
   if (!send_tune(r, r->wanted_hz, r->wanted_mode)) {
      return false;
   }
   return true;
}
static bool receive_message(struct owrx_receiver *r, const uint8_t *data, size_t size) {
   if (!size || size > OWRX_MAX_FRAME || memchr(data, 0, size)) {
      return false;
   }
   char *text = malloc(size + 1u);
   if (!text) {
      return false;
   }
   memcpy(text, data, size);
   text[size] = 0;
   if (!strncmp(text, "CLIENT DE SERVER", 16)) {
      r->handshake = true;
      if (!ws_send(r, "{\"type\":\"connectionproperties\",\"params\":{\"output_rate\":12000,\"hd_output_rate\":12000}}")) {
         free(text);
         return false;
      }
      if (r->profile[0]) {
         char request[280];
         snprintf(request, sizeof(request), "{\"type\":\"selectprofile\",\"params\":{\"profile\":\"%s\"}}", r->profile);
         if (!ws_send(r, request)) {
            free(text);
            return false;
         }
      }
      free(text);
      return true;
   }
   dict *d = json2dict(text);
   free(text);
   if (!d) {
      return false;
   }
   const char *type = dict_get(d, "type", "");
   bool ok = true;
   if (!strcmp(type, "config")) {
      ok = message_config(r, d);
   } else if (!strcmp(type, "receiver_details")) {
      if (r->host.metadata) {
         const char *name = dict_get(d, "value.name", NULL);
         const char *location = dict_get(d, "value.location", NULL);
         if (name) {
            r->host.metadata(r->host.user, "name", name);
         }
         if (location) {
            r->host.metadata(r->host.user, "location", location);
         }
      }
   } else if (!strcmp(type, "sdr_error") || !strcmp(type, "backoff") || !strcmp(type, "demodulator_error")) {
      const char *value = dict_get(d, "value", NULL);
      if (!value) {
         value = dict_get(d, "reason", "OpenWebRX refused receiver session");
      }
      fail(r, value);
   }
   dict_free(d);
   return ok;
}
static void audio_frame(struct owrx_receiver *r, const uint8_t *data, size_t len) {
   if (!r->configured || !len) {
      return;
   }
   bool emitted = false;
   if (r->compressed_audio) {
      /* Fixed-size chunks avoid unbounded allocation from a remote peer. */
      int16_t pcm[8192];
      while (len) {
         size_t take = len > sizeof(pcm) / 4 ? sizeof(pcm) / 4 : len;
         size_t count = adpcm_audio(&r->audio, data, take, pcm, 8192);
         if (count) {
            emitted = true;
            if (r->host.audio_pcm16) {
               r->host.audio_pcm16(r->host.user, pcm, count, OWRX_RATE);
            }
         }
         data += take;
         len -= take;
      }
   } else {
      if (len & 1u) {
         return;
      }
      int16_t pcm[8192];
      while (len) {
         size_t samples = len / 2u;
         if (samples > 8192u) {
            samples = 8192u;
         }
         for (size_t i = 0; i < samples; i++) {
            pcm[i] = (int16_t)((uint16_t)data[i * 2u] | ((uint16_t)data[i * 2u + 1u] << 8));
         }
         emitted = true;
         if (r->host.audio_pcm16) {
            r->host.audio_pcm16(r->host.user, pcm, samples, OWRX_RATE);
         }
         data += samples * 2u;
         len -= samples * 2u;
      }
   }
   if (!emitted) {
      return;
   }
   r->last_audio = tick();
   if (!r->online) {
      r->online = true;
      r->hz = r->wanted_hz;
      snprintf(r->mode, sizeof(r->mode), "%s", r->wanted_mode);
      report_state(r);
      status(r, "OpenWebRX receiver online (12 kHz mono audio)");
   }
   if (r->request) {
      r->hz = r->wanted_hz;
      snprintf(r->mode, sizeof(r->mode), "%s", r->wanted_mode);
      report_state(r);
      if (r->host.complete) {
         r->host.complete(r->host.user, r->request, true);
      }
      r->request = 0;
   }
}
static void fft_frame(struct owrx_receiver *r, const uint8_t *data, size_t len) {
   if (!r->fft_enabled || !r->configured || !r->span) {
      return;
   }
   float values[32768];
   size_t count = 0;
   if (r->compressed_fft) {
      /* OpenWebRX independently resets IMA state for each FFT row. The
       * first four decoded samples are its compression padding. */
      owrx_adpcm decoder = {0};
      for (size_t i = 0; i < len && count + 2 <= 32768u; i++) {
         values[count++] = (float)adpcm_sample(&decoder, data[i] & 15u) / 100.0f;
         values[count++] = (float)adpcm_sample(&decoder, data[i] >> 4) / 100.0f;
      }
      if (count <= 10u) {
         return;
      }
      memmove(values, values + 10, (count - 10u) * sizeof(*values));
      count -= 10u;
   } else {
      if ((len & 3u) || len / 4u > 32768u) {
         return;
      }
      count = len / 4u;
      for (size_t i = 0; i < count; i++) {
         uint32_t bits = (uint32_t)data[4 * i] | ((uint32_t)data[4 * i + 1] << 8) | ((uint32_t)data[4 * i + 2] << 16) | ((uint32_t)data[4 * i + 3] << 24);
         memcpy(&values[i], &bits, sizeof(bits));
      }
   }
   if (count < 32u) {
      return;
   }
   rr_bridge_spectrum_row row = {0};
   row.magic = RR_BRIDGE_SPECTRUM_MAGIC;
   row.version = 1;
   row.bins = RR_BRIDGE_SPECTRUM_BINS;
   uint64_t half = r->span / 2u;
   row.low_hz = r->center > half ? r->center - half : 0;
   row.high_hz = r->center + half;
   row.sequence = ++r->rows;
   for (size_t i = 0; i < RR_BRIDGE_SPECTRUM_BINS; i++) {
      size_t from = i * count / RR_BRIDGE_SPECTRUM_BINS;
      size_t to = (i + 1u) * count / RR_BRIDGE_SPECTRUM_BINS;
      if (to <= from) {
         to = from + 1u;
      }
      if (to > count) {
         to = count;
      }
      double sum = 0;
      for (size_t j = from; j < to; j++) {
         sum += isfinite(values[j]) ? values[j] : -140.0;
      }
      double level = sum / (double)(to - from);
      /* Row IPC is an 8-bit power palette, mapping -140..0 dBFS. */
      int v = (int)((level + 140.0) * 255.0 / 140.0);
      if (v < 0) {
         v = 0;
      }
      if (v > 255) {
         v = 255;
      }
      row.power[i] = (uint8_t)v;
   }
   rr_bridge_spectrum_send(RR_BRIDGE_SPECTRUM_FD, &row);
   r->last_fft = tick();
}
static bool owrx_receive(void *instance, const void *frame, size_t length) {
   struct owrx_receiver *r = instance;
   if (!r || !frame || !length || length > OWRX_MAX_FRAME) {
      return false;
   }
   const uint8_t *data = frame;
   if (data[0] == '{' || !memcmp(data, "CLIENT DE SERVER", length < 16u ? length : 16u)) {
      return receive_message(r, data, length);
   }
   if (length < 2u) {
      return false;
   }
   if (data[0] == 2u) {
      audio_frame(r, data + 1, length - 1u);
   } else if (data[0] == 1u) {
      fft_frame(r, data + 1, length - 1u);
   }
   return true;
}
static void websocket(rr_transport_t *t, enum rr_transport_event event, rr_transport_channel_t *channel, const uint8_t *data, size_t size, void *opaque) {
   (void)channel;
   struct owrx_receiver *r = opaque;
   if (event == RR_TRANSPORT_EVENT_OPEN) {
      if (!ws_send(r, "SERVER DE CLIENT client=rustyrig type=receiver")) {
         fail(r, "OpenWebRX handshake could not be sent");
      }
   } else if (event == RR_TRANSPORT_EVENT_MESSAGE || event == RR_TRANSPORT_EVENT_BINARY_MESSAGE) {
      if (!owrx_receive(r, data, size)) {
         fail(r, "Malformed OpenWebRX receiver frame");
      }
   } else if (event == RR_TRANSPORT_EVENT_ERROR && !r->stopped) {
      fail(r, "OpenWebRX WebSocket transport error");
   } else if (event == RR_TRANSPORT_EVENT_CLOSE && !r->stopped) {
      fail(r, "OpenWebRX WebSocket closed");
   }
   (void)t;
}
static void *owrx_create(const rrp_sdr_host_t *host) {
   struct owrx_receiver *r = host ? calloc(1, sizeof(*r)) : NULL;
   if (!r) {
      return NULL;
   }
   r->host = *host;
   r->compressed_audio = true;
   r->compressed_fft = true;
   adpcm_reset(&r->audio);
   return r;
}
static void owrx_destroy(void *instance) {
   struct owrx_receiver *r = instance;
   if (!r) {
      return;
   }
   r->stopped = true;
   if (r->ws) {
      rr_transport_close(r->ws);
      rr_transport_poll(r->ws, 0);
      if (rr_transport_state(r->ws) == RR_TRANSPORT_CLOSED) {
         rr_transport_wss_release(r->ws);
      }
   }
   free(r);
}
static bool owrx_capabilities(void *instance, rrp_sdr_capabilities_t *out) {
   struct owrx_receiver *r = instance;
   if (!r || !out) {
      return false;
   }
   /* A profile's tuning range is its own sample window, not the union
    * of every unrelated device/profile advertised by a server. */
   uint64_t half = r->configured ? r->span / 2u : 0u;
   *out = (rrp_sdr_capabilities_t){.rx = true,
                                   .rx_audio = true,
                                   .rx_waterfall = true,
                                   .rx_min_hz = r->configured && r->center > half ? r->center - half : 0,
                                   .rx_max_hz = r->configured ? r->center + half : UINT64_C(10000000000),
                                   .rx_modes = "USB LSB AM NFM WFM CW"};
   return true;
}
static bool owrx_start(void *instance) {
   struct owrx_receiver *r = instance;
   const char *host = setting(r, "host");
   const char *port = setting(r, "port");
   const char *secure = setting(r, "secure");
   const char *profile = setting(r, "profile");
   const char *frequency = setting(r, "frequency");
   const char *mode = setting(r, "mode");
   if (!host || !*host || strlen(host) > 253u || strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != strlen(host)) {
      return false;
   }
   unsigned long number = 8073u;
   if (port && *port) {
      char *end = NULL;
      number = strtoul(port, &end, 10);
      if (end == port || *end || number < 1u || number > 65535u) {
         return false;
      }
   }
   bool tls = secure && (!strcasecmp(secure, "true") || !strcmp(secure, "1") || !strcasecmp(secure, "yes"));
   if (profile && *profile) {
      if (strlen(profile) >= sizeof(r->profile) || strspn(profile, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-|.") != strlen(profile)) {
         return false;
      }
      snprintf(r->profile, sizeof(r->profile), "%s", profile);
   }
   if (frequency && *frequency) {
      char *end = NULL;
      unsigned long long hz = strtoull(frequency, &end, 10);
      if (end == frequency || *end || hz > UINT64_C(10000000000)) {
         return false;
      }
      r->wanted_hz = hz;
   }
   if (mode && *mode) {
      char converted[16];
      if (!mode_name(mode, converted, sizeof(converted))) {
         return false;
      }
      snprintf(r->wanted_mode, sizeof(r->wanted_mode), "%s", converted);
   }
   int n = snprintf(r->url, sizeof(r->url), "%s://%s:%lu/ws/", tls ? "wss" : "ws", host, number);
   if (n < 0 || (size_t)n >= sizeof(r->url)) {
      return false;
   }
   r->started = true;
   r->retry = 0;
   return true;
}
static void owrx_poll(void *instance) {
   struct owrx_receiver *r = instance;
   if (!r || !r->started || r->stopped) {
      return;
   }
   uint64_t now = tick();
   if (!r->ws && r->attempts < OWRX_RETRY_MAX && now >= r->retry) {
      r->attempts++;
      r->failed = false;
      r->handshake = false;
      r->configured = false;
      r->dsp_started = false;
      r->online = false;
      adpcm_reset(&r->audio);
      const char *proxy=setting(r,"proxy");
      rr_wss_client_options_proxy_t options={.secure={.user_agent="RustyRig/rrbridge-openwebrx"},.proxy_url=proxy};
      r->ws = proxy && *proxy ?
          rr_transport_wss_connect_proxy(r->url,&options,websocket,r) :
          rr_transport_wss_connect(r->url,(const rr_wss_client_options_t *)&options,websocket,r);
      r->deadline = now + UINT64_C(12000000);
      if (!r->ws) {
         r->retry = now + UINT64_C(2000000);
      }
   }
   if (r->ws) {
      rr_transport_poll(r->ws, 0);
      uint64_t rx = 0, tx = 0;
      rr_transport_wss_traffic(r->ws, &rx, &tx);
      if (rx >= r->last_rx) {
         r->traffic_rx += rx - r->last_rx;
      }
      if (tx >= r->last_tx) {
         r->traffic_tx += tx - r->last_tx;
      }
      r->last_rx = rx;
      r->last_tx = tx;
      if (rr_transport_state(r->ws) == RR_TRANSPORT_CLOSED) {
         rr_transport_wss_release(r->ws);
         r->ws = NULL;
         r->last_rx = r->last_tx = 0;
         r->retry = now + UINT64_C(2000000) * r->attempts;
      }
   }
   if (!r->ws && r->attempts >= OWRX_RETRY_MAX && !r->online && !r->terminal_reported) {
      r->terminal_reported = true;
      fail(r, "OpenWebRX connection retries exhausted");
      if (r->host.metadata)
         r->host.metadata(r->host.user, "connection.terminal",
                          "OpenWebRX connection retries exhausted");
   }
   if (r->ws && !r->online && now > r->deadline) {
      fail(r, "OpenWebRX handshake/audio timeout");
   }
   if (r->ws && r->online && r->last_audio && now - r->last_audio > UINT64_C(12000000)) {
      fail(r, "OpenWebRX audio stream stalled");
   }
   if (r->request && now > r->deadline) {
      fail(r, "OpenWebRX tuning request timed out");
   }
   if (r->host.metadata && (!r->reported || now - r->reported > UINT64_C(1000000))) {
      char value[40];
      snprintf(value, sizeof(value), "%" PRIu64, r->traffic_rx);
      r->host.metadata(r->host.user, "traffic.rx", value);
      snprintf(value, sizeof(value), "%" PRIu64, r->traffic_tx);
      r->host.metadata(r->host.user, "traffic.tx", value);
      r->reported = now;
   }
}
static bool owrx_tune(void *instance, uint64_t hz, const char *mode, char *command, size_t capacity) {
   struct owrx_receiver *r = instance;
   char mod[16];
   if (!r || !command || !capacity || !mode_name(mode, mod, sizeof(mod))) {
      return false;
   }
   if (r->configured && !in_profile(r, hz)) {
      return false;
   }
   int n = snprintf(command, capacity, "OWRX profile tune %" PRIu64 " %s", hz, mod);
   return n > 0 && (size_t)n < capacity;
}
static bool owrx_set_receiver(void *instance, uint64_t request, uint64_t hz, const char *mode) {
   struct owrx_receiver *r = instance;
   if (!r || !r->online || !request || r->request || !in_profile(r, hz)) {
      return false;
   }
   if (!send_tune(r, hz, mode)) {
      return false;
   }
   r->wanted_hz = hz;
   snprintf(r->wanted_mode, sizeof(r->wanted_mode), "%s", mode);
   r->request = request;
   r->deadline = tick() + UINT64_C(4000000);
   return true;
}
static bool owrx_waterfall(void *instance, bool enabled, unsigned zoom, uint64_t center_hz) {
   struct owrx_receiver *r = instance;
   (void)zoom;
   (void)center_hz;
   if (!r) {
      return false;
   }
   r->fft_enabled = enabled;
   return true;
}
static const rrp_sdr_driver_t owrx_driver = {.abi_version = RRP_SDR_ABI_VERSION,
                                             .name = "openwebrx",
                                             .create = owrx_create,
                                             .destroy = owrx_destroy,
                                             .capabilities = owrx_capabilities,
                                             .start = owrx_start,
                                             .poll = owrx_poll,
                                             .set_receiver = owrx_set_receiver,
                                             .tune = owrx_tune,
                                             .receive = owrx_receive,
                                             .set_waterfall = owrx_waterfall};
rr_module_event_t modexports[] = {{0}};
bool rr_module_init(void) {
   return rrp_sdr_register(&owrx_driver);
}
void rr_module_shutdown(void) {
   rrp_sdr_unregister(&owrx_driver);
}
