// SPDX-License-Identifier: GPL-2.0-only
/* SpyServer protocol adapter. Airspy/RTL-SDR IQ over native TCP.
 * Wire structures and command IDs follow the public SpyServer v2 protocol.
 * No demodulation or SDR graph logic belongs in this module. */
#include <librrprotocol/bridge.sdr.h>
#include <librrprotocol/bridge.iq.h>
#include <rrbridge/spectrum.row.h>
#include <librustyaxe/module.h>
#include <librustyaxe/transport.h>
#include <librustyaxe/transport.tcp.h>
#include <librustyaxe/core.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <errno.h>

#define SPY_VERSION ((2u << 24) | 1700u)
#define SPY_MAX_BODY (1024u * 1024u)
#define SPY_DEFAULT_PORT 5555u
#define SPY_CMD_HELLO 0u
#define SPY_CMD_SET 2u
#define SPY_SETTING_STREAM_MODE 0u
#define SPY_SETTING_STREAM_ENABLED 1u
#define SPY_SETTING_IQ_FORMAT 100u
#define SPY_SETTING_IQ_FREQUENCY 101u
#define SPY_SETTING_IQ_DECIMATION 102u
#define SPY_SETTING_FFT_FORMAT 200u
#define SPY_SETTING_FFT_FREQUENCY 201u
#define SPY_SETTING_FFT_DISPLAY_PIXELS 205u
#define SPY_MSG_DEVICE_INFO 0u
#define SPY_MSG_CLIENT_SYNC 1u
#define SPY_MSG_UINT8_IQ 100u
#define SPY_MSG_INT16_IQ 101u
#define SPY_MSG_FLOAT_IQ 103u
#define SPY_MSG_UINT8_FFT 301u

typedef struct {
   rrp_sdr_host_t host;
   rr_transport_t *tcp;
   char hostname[254], mode[16];
   unsigned port, attempts;
   bool started, configured, device_info, sync_info, online, waterfall, stopped;
   bool can_control;
   uint32_t device_type, maximum_rate, stages, minimum_stage, forced_format;
   uint32_t min_hz, max_hz, min_iq_hz, max_iq_hz;
   uint32_t sample_rate, format, decimation, fft_sequence;
   uint64_t frequency, iq_center, fft_center, last_iq, reconnect_at, started_at;
   uint8_t header[20], *body;
   size_t header_used, body_size, body_used;
   uint32_t msg_type, msg_flags, msg_stream, msg_sequence;
   uint64_t traffic_rx, iq_frames;
} spy_receiver;

static uint32_t le32(const uint8_t *p) {
   return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void put32(uint8_t *p, uint32_t n) {
   p[0] = (uint8_t)n;
   p[1] = (uint8_t)(n >> 8);
   p[2] = (uint8_t)(n >> 16);
   p[3] = (uint8_t)(n >> 24);
}
static const char *setting(spy_receiver *r, const char *key) {
   return r->host.setting ? r->host.setting(r->host.user, key) : NULL;
}
static void note(spy_receiver *r, const char *message) {
   if (r->host.status) {
      r->host.status(r->host.user, message);
   }
}
static bool parse_uint(const char *text, uint32_t min, uint32_t max, uint32_t *value) {
   if (!text || !*text) {
      return false;
   }
   char *end = NULL;
   errno = 0;
   unsigned long long n = strtoull(text, &end, 10);
   if (errno || end == text || *end || n < min || n > max) {
      return false;
   }
   *value = (uint32_t)n;
   return true;
}
static bool spy_mode(const char *m) {
   return m &&
          (!strcasecmp(m, "AM") || !strcasecmp(m, "NFM") || !strcasecmp(m, "FM") || !strcasecmp(m, "USB") || !strcasecmp(m, "LSB") || !strcasecmp(m, "CW"));
}
static void state(spy_receiver *r, bool online) {
   if (r->host.state) {
      r->host.state(r->host.user, online, r->frequency, r->mode);
   }
}
static void offline(spy_receiver *r) {
   if (r->online) {
      state(r, false);
   }
   r->online = false;
   r->configured = false;
   r->device_info = r->sync_info = false;
   r->can_control = false;
   r->iq_center = 0;
   r->header_used = r->body_used = r->body_size = 0;
   r->sample_rate = 0;
}
static bool send_command(spy_receiver *r, uint32_t command, const uint8_t *body, size_t length) {
   if (!r->tcp || rr_transport_state(r->tcp) != RR_TRANSPORT_OPEN || length > 256) {
      return false;
   }
   uint8_t msg[8 + 256];
   put32(msg, command);
   put32(msg + 4, (uint32_t)length);
   if (length) {
      memcpy(msg + 8, body, length);
   }
   return rr_transport_send_message(r->tcp, msg, 8 + length) == RR_TRANSPORT_OK;
}
static bool send_setting(spy_receiver *r, uint32_t setting, uint32_t value) {
   uint8_t body[8];
   put32(body, setting);
   put32(body + 4, value);
   return send_command(r, SPY_CMD_SET, body, sizeof(body));
}
static bool handshake(spy_receiver *r) {
   static const char agent[] = "RustyRig/rrbridge-spyserver";
   uint8_t hello[4 + sizeof(agent) - 1];
   put32(hello, SPY_VERSION);
   memcpy(hello + 4, agent, sizeof(agent) - 1);
   return send_command(r, SPY_CMD_HELLO, hello, sizeof(hello));
}
static bool configure(spy_receiver *r) {
   if (r->configured || !r->device_info || !r->sync_info) {
      return true;
   }
   if (r->stages >= 31 || r->minimum_stage > r->stages || r->maximum_rate < 48000 || r->maximum_rate > 40000000 || r->min_hz >= r->max_hz) {
      return false;
   }
   /* Prefer the lowest upstream bandwidth that still yields a useful
    * audio slice. Stage 0 is full IQ; stage N divides the sample clock by 2^N.
    * Respect the server's advertised minimum decimation. */
   uint32_t chosen = r->minimum_stage;
   for (uint32_t stage = r->minimum_stage; stage <= r->stages; stage++) {
      uint32_t rate = r->maximum_rate >> stage;
      if (rate < 48000) {
         break;
      }
      chosen = stage;
      if (rate <= 192000) {
         break;
      }
   }
   uint32_t rate = r->maximum_rate >> chosen;
   if (rate < 48000 || rate > 40000000) {
      return false;
   }
   unsigned format = r->forced_format;
   const char *preferred = setting(r, "iq-format");
   if (!format) {
      format = (!preferred || !*preferred || !strcasecmp(preferred, "u8")) ? 1u : !strcasecmp(preferred, "s16") ? 2u : !strcasecmp(preferred, "f32") ? 4u : 0u;
   }
   if (format != 1 && format != 2 && format != 4) {
      note(r, "SpyServer requires an unsupported IQ sample format");
      return false;
   }
   if (!r->can_control && r->iq_center) {
      /* An upstream receiver marked read-only still permits software
       * demodulation of its existing IQ span. Do not retune its device. */
      r->frequency = r->iq_center;
   }
   if (r->frequency < r->min_hz || r->frequency > r->max_hz || (r->min_iq_hz && r->frequency < r->min_iq_hz) || (r->max_iq_hz && r->frequency > r->max_iq_hz)) {
      /* A directory entry can span VHF and HF devices; use the server's
       * currently configured IQ center rather than an invalid HF default. */
      uint32_t target = r->min_iq_hz ? r->min_iq_hz : r->min_hz;
      if (target < r->min_hz) {
         target = r->min_hz;
      }
      r->frequency = target;
   }
   if (!send_setting(r, SPY_SETTING_IQ_FORMAT, format) || !send_setting(r, SPY_SETTING_IQ_DECIMATION, chosen) ||
       (r->can_control && !send_setting(r, SPY_SETTING_IQ_FREQUENCY, (uint32_t)r->frequency)) ||
       !send_setting(r, SPY_SETTING_STREAM_MODE, r->waterfall ? 5u : 1u) || !send_setting(r, SPY_SETTING_STREAM_ENABLED, 1u)) {
      return false;
   }
   if (r->can_control) {
      r->iq_center = r->frequency;
   }
   r->format = format;
   r->decimation = chosen;
   r->sample_rate = rate;
   r->configured = true;
   if (r->host.metadata) {
      char value[24];
      snprintf(value, sizeof(value), "%u", rate);
      r->host.metadata(r->host.user, "iq.rate", value);
      r->host.metadata(r->host.user, "tuning.confirmation", "command-only");
   }
   return true;
}
static bool send_iq(spy_receiver *r, const uint8_t *bytes, size_t length, unsigned format) {
   size_t stride = rrp_bridge_iq_sample_size(format);
   if (!stride || length % stride) {
      return false;
   }
   size_t samples = length / stride;
   if (!samples || samples > 262144u) {
      return false;
   }
   for (size_t i = 0; i < samples;) {
      size_t take = samples - i;
      if (take > RRP_BRIDGE_IQ_SAMPLES) {
         take = RRP_BRIDGE_IQ_SAMPLES;
      }
      if (r->host.iq) {
         r->host.iq(r->host.user, bytes + i * stride, take, r->sample_rate, r->iq_center ? r->iq_center : r->frequency, format);
      }
      i += take;
   }
   r->last_iq = mono_us();
   r->iq_frames++;
   if (!r->online && r->configured) {
      r->online = true;
      state(r, true);
      note(r, "SpyServer streaming decimated IQ (remote tuning has no hardware readback)");
   }
   return true;
}
static bool publish_fft(spy_receiver *r, const uint8_t *data, size_t len) {
   if (!r->waterfall || !len || len > 32768u) {
      return true;
   }
   uint64_t span = r->maximum_rate;
   if (!span || span > 40000000) {
      span = r->sample_rate;
   }
   uint64_t center = r->fft_center ? r->fft_center : r->frequency;
   rr_bridge_spectrum_row row = {0};
   row.magic = RR_BRIDGE_SPECTRUM_MAGIC;
   row.version = 1;
   row.bins = RR_BRIDGE_SPECTRUM_BINS;
   row.low_hz = center > span / 2 ? center - span / 2 : 1;
   row.high_hz = center + span / 2;
   row.sequence = ++r->fft_sequence;
   for (unsigned i = 0; i < RR_BRIDGE_SPECTRUM_BINS; i++) {
      size_t idx = (size_t)i * len / RR_BRIDGE_SPECTRUM_BINS;
      row.power[i] = data[idx];
   }
   (void)rr_bridge_spectrum_send(RR_BRIDGE_SPECTRUM_FD, &row);
   return true;
}
static bool message(spy_receiver *r) {
   const uint8_t *d = r->body;
   size_t n = r->body_size;
   switch (r->msg_type) {
      case SPY_MSG_DEVICE_INFO:
         if (n < 48) {
            return false;
         }
         r->device_type = le32(d);
         r->maximum_rate = le32(d + 8);
         r->stages = le32(d + 16);
         r->min_hz = le32(d + 28);
         r->max_hz = le32(d + 32);
         r->minimum_stage = le32(d + 40);
         r->forced_format = le32(d + 44);
         r->device_info = true;
         return configure(r);
      case SPY_MSG_CLIENT_SYNC:
         if (n < 36) {
            return false;
         }
         r->can_control = le32(d) != 0;
         r->iq_center = le32(d + 12);
         r->fft_center = le32(d + 16);
         r->min_iq_hz = le32(d + 20);
         r->max_iq_hz = le32(d + 24);
         r->sync_info = true;
         return configure(r);
      case SPY_MSG_UINT8_IQ:
      case SPY_MSG_INT16_IQ:
      case SPY_MSG_FLOAT_IQ:
         if (!r->configured || !r->sample_rate) {
            return false;
         }
         /* Server may force a different format; reject rather than
          * interpreting samples as another type or producing noise. */
         if ((r->msg_type == SPY_MSG_UINT8_IQ && r->format != 1) || (r->msg_type == SPY_MSG_INT16_IQ && r->format != 2) ||
             (r->msg_type == SPY_MSG_FLOAT_IQ && r->format != 4)) {
            return false;
         }
         return send_iq(r, d, n, r->format == 1 ? RRP_BRIDGE_IQ_CU8 : r->format == 2 ? RRP_BRIDGE_IQ_CS16 : RRP_BRIDGE_IQ_CF32);
      case SPY_MSG_UINT8_FFT:
         return publish_fft(r, d, n);
      default:
         return true; /* status and optional formats */
   }
}
static bool receive_stream(spy_receiver *r, const void *data, size_t len) {
   if (!r || !data || len > 65536 || !r->body) {
      return false;
   }
   const uint8_t *p = data;
   while (len) {
      if (r->header_used < 20) {
         size_t take = 20 - r->header_used;
         if (take > len) {
            take = len;
         }
         memcpy(r->header + r->header_used, p, take);
         r->header_used += take;
         p += take;
         len -= take;
         if (r->header_used == 20) {
            uint32_t protocol = le32(r->header);
            if ((protocol >> 24) != 2) {
               return false;
            }
            r->msg_type = le32(r->header + 4) & 0xffffu;
            r->msg_flags = le32(r->header + 4) >> 16;
            r->msg_stream = le32(r->header + 8);
            r->msg_sequence = le32(r->header + 12);
            r->body_size = le32(r->header + 16);
            r->body_used = 0;
            if (r->body_size > SPY_MAX_BODY) {
               return false;
            }
            if (!r->body_size) {
               if (!message(r)) {
                  return false;
               }
               r->header_used = 0;
            }
         }
         continue;
      }
      size_t take = r->body_size - r->body_used;
      if (take > len) {
         take = len;
      }
      memcpy(r->body + r->body_used, p, take);
      r->body_used += take;
      p += take;
      len -= take;
      if (r->body_used == r->body_size) {
         r->traffic_rx += r->body_size;
         if (!message(r)) {
            return false;
         }
         r->header_used = r->body_used = r->body_size = 0;
      }
   }
   return true;
}
static void tcp_event(rr_transport_t *tcp, enum rr_transport_event event, rr_transport_channel_t *channel, const uint8_t *bytes, size_t len, void *user) {
   (void)tcp;
   (void)channel;
   spy_receiver *r = user;
   if (event == RR_TRANSPORT_EVENT_OPEN) {
      r->started_at = mono_us();
      if (!handshake(r) && r->tcp) {
         rr_transport_close(r->tcp);
      }
   } else if (event == RR_TRANSPORT_EVENT_STREAM_DATA) {
      if (!receive_stream(r, bytes, len) && r->tcp) {
         note(r, "SpyServer rejected malformed or unsupported protocol data");
         rr_transport_close(r->tcp);
      }
   } else if (event == RR_TRANSPORT_EVENT_ERROR) {
      note(r, "SpyServer TCP connection failed");
   } else if (event == RR_TRANSPORT_EVENT_CLOSE) {
      offline(r);
   }
}
static void *spy_create(const rrp_sdr_host_t *host) {
   if (!host) {
      return NULL;
   }
   spy_receiver *r = calloc(1, sizeof(*r));
   if (!r) {
      return NULL;
   }
   r->body = malloc(SPY_MAX_BODY);
   if (!r->body) {
      free(r);
      return NULL;
   }
   r->host = *host;
   r->port = SPY_DEFAULT_PORT;
   r->frequency = 7100000;
   r->min_hz = 1000;
   r->max_hz = UINT32_MAX;
   snprintf(r->mode, sizeof(r->mode), "USB");
   return r;
}
static void spy_destroy(void *instance) {
   spy_receiver *r = instance;
   if (!r) {
      return;
   }
   if (r->tcp) {
      rr_transport_close(r->tcp);
      rr_transport_poll(r->tcp, 0);
      if (rr_transport_state(r->tcp) == RR_TRANSPORT_CLOSED) {
         rr_transport_tcp_release(r->tcp);
      }
   }
   free(r->body);
   free(r);
}
static bool spy_caps(void *instance, rrp_sdr_capabilities_t *out) {
   spy_receiver *r = instance;
   if (!r || !out) {
      return false;
   }
   memset(out, 0, sizeof(*out));
   out->rx = true;
   out->rx_iq = true;
   out->rx_audio = true;
   out->rx_waterfall = true;
   out->waterfall_zoom = true;
   out->waterfall_zoom_min = 0;
   out->waterfall_zoom_max = 0;
   out->rx_min_hz = r->min_hz;
   out->rx_max_hz = r->max_hz;
   out->rx_modes = "AM NFM FM USB LSB CW";
   return true;
}
static bool spy_start(void *instance) {
   spy_receiver *r = instance;
   if (!r) {
      return false;
   }
   const char *host = setting(r, "host");
   if (!host || !*host || strlen(host) >= sizeof(r->hostname) ||
       strspn(host, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-") != strlen(host)) {
      return false;
   }
   snprintf(r->hostname, sizeof(r->hostname), "%s", host);
   const char *s = setting(r, "port");
   if (s && *s) {
      uint32_t port = 0;
      if (!parse_uint(s, 1, 65535, &port)) {
         return false;
      }
      r->port = port;
   }
   s = setting(r, "frequency");
   if (s && *s) {
      uint32_t hz = 0;
      if (!parse_uint(s, 1000, UINT32_MAX, &hz)) {
         return false;
      }
      r->frequency = hz;
   }
   s = setting(r, "mode");
   if (s && *s) {
      if (!spy_mode(s) || strlen(s) >= sizeof(r->mode)) {
         return false;
      }
      snprintf(r->mode, sizeof(r->mode), "%s", s);
   }
   r->started = true;
   r->reconnect_at = 0;
   return true;
}
static void spy_poll(void *instance) {
   spy_receiver *r = instance;
   if (!r || !r->started || r->stopped) {
      return;
   }
   uint64_t now = mono_us();
   if (!r->tcp && now >= r->reconnect_at) {
      rr_tcp_client_options_t options = {.host = r->hostname, .port = (uint16_t)r->port, .tls = false};
      r->tcp = rr_transport_tcp_connect(&options, tcp_event, r);
      if (!r->tcp) {
         if (r->attempts < 10) {
            r->attempts++;
         }
         r->reconnect_at = now + (uint64_t)r->attempts * 3000000;
      }
   }
   if (r->tcp) {
      rr_transport_poll(r->tcp, 0);
      if (rr_transport_state(r->tcp) == RR_TRANSPORT_CLOSED) {
         rr_transport_tcp_release(r->tcp);
         r->tcp = NULL;
         offline(r);
         if (r->attempts < 10) {
            r->attempts++;
         }
         r->reconnect_at = now + (uint64_t)r->attempts * 3000000;
      } else if (r->started_at && !r->online && now - r->started_at > 15000000) {
         note(r, "SpyServer handshake or first IQ frame timed out");
         rr_transport_close(r->tcp);
      } else if (r->online && now - r->last_iq > 12000000) {
         note(r, "SpyServer IQ stalled; reconnecting");
         rr_transport_close(r->tcp);
      }
   }
}
static bool spy_tune(void *instance, uint64_t hz, const char *mode, char *out, size_t capacity) {
   spy_receiver *r = instance;
   if (!r || !out || !capacity || !spy_mode(mode) || hz < r->min_hz || hz > r->max_hz || (r->min_iq_hz && hz < r->min_iq_hz) ||
       (r->max_iq_hz && hz > r->max_iq_hz)) {
      return false;
   }
   int n = snprintf(out, capacity, "SpyServer IQ center=%llu mode=%s", (unsigned long long)hz, mode);
   return n > 0 && (size_t)n < capacity;
}
static bool spy_set(void *instance, uint64_t request, uint64_t hz, const char *mode) {
   spy_receiver *r = instance;
   if (!r || !r->online || !request || !spy_mode(mode) || hz < r->min_hz || hz > r->max_hz || (r->min_iq_hz && hz < r->min_iq_hz) ||
       (r->max_iq_hz && hz > r->max_iq_hz)) {
      return false;
   }
   if (!r->can_control) {
      /* A read-only server can still be digitally tuned inside the
       * decimated passband. The owner's RF center is never changed. */
      int64_t delta = (int64_t)hz - (int64_t)r->iq_center;
      int64_t edge = (int64_t)r->sample_rate / 2 - 12000;
      if (edge <= 0 || delta < -edge || delta > edge) {
         return false;
      }
   } else if (!send_setting(r, SPY_SETTING_IQ_FREQUENCY, (uint32_t)hz)) {
      return false;
   } else {
      r->iq_center = hz;
   }
   r->frequency = hz;
   snprintf(r->mode, sizeof(r->mode), "%s", mode);
   if (r->waterfall && r->can_control) {
      send_setting(r, SPY_SETTING_FFT_FREQUENCY, (uint32_t)hz);
   }
   state(r, true);
   if (r->host.complete) {
      r->host.complete(r->host.user, request, true);
   }
   return true;
}
static bool spy_waterfall(void *instance, bool enabled, unsigned zoom, uint64_t center_hz) {
   spy_receiver *r = instance;
   (void)zoom;
   if (!r) {
      return false;
   }
   r->waterfall = enabled;
   if (!r->configured) {
      return true;
   }
   uint64_t center = center_hz ? center_hz : r->frequency;
   if (center > UINT32_MAX) {
      return false;
   }
   if (enabled && (!send_setting(r, SPY_SETTING_FFT_FORMAT, 1) || !send_setting(r, SPY_SETTING_FFT_DISPLAY_PIXELS, 1024) ||
                   !send_setting(r, SPY_SETTING_FFT_FREQUENCY, (uint32_t)center))) {
      return false;
   }
   return send_setting(r, SPY_SETTING_STREAM_MODE, enabled ? 5u : 1u);
}
static bool spy_receive(void *instance, const void *bytes, size_t len) {
   return receive_stream(instance, bytes, len);
}
static const rrp_sdr_driver_t spy_driver = {.abi_version = RRP_SDR_ABI_VERSION,
                                            .name = "spyserver",
                                            .create = spy_create,
                                            .destroy = spy_destroy,
                                            .capabilities = spy_caps,
                                            .start = spy_start,
                                            .poll = spy_poll,
                                            .set_receiver = spy_set,
                                            .tune = spy_tune,
                                            .receive = spy_receive,
                                            .set_waterfall = spy_waterfall};
rr_module_event_t modexports[] = {{0}};
bool rr_module_init(void) {
   return rrp_sdr_register(&spy_driver);
}
void rr_module_shutdown(void) {
   rrp_sdr_unregister(&spy_driver);
}
