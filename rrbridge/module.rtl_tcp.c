// SPDX-License-Identifier: GPL-2.0-only
/* External rtl_tcp receiver. One isolated connection per rrbridge worker.
 * rtl_tcp sends unsigned interleaved 8-bit I/Q. This module never demodulates:
 * the generic bridge host/rrclient/rrserver IQ slice owns PCM conversion. */
#include <librrprotocol/bridge.sdr.h>
#include <librrprotocol/bridge.iq.h>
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

#define RTL_DEFAULT_RATE 240000u
#define RTL_DEFAULT_PORT 1234u
#define RTL_IQ_BYTES (2u * RRP_BRIDGE_IQ_SAMPLES)
typedef struct {
   rrp_sdr_host_t host;
   rr_transport_t *tcp;
   char hostname[254], mode[16];
   unsigned port, rate, attempts;
   uint64_t frequency, center_hz, minimum, maximum;
   uint64_t reconnect_at, last_sample;
   uint8_t header[12], iq[RTL_IQ_BYTES];
   size_t header_used, iq_used;
   bool started, ready, online, offline, stopped;
   uint64_t rx_bytes;
} rtl_tcp_receiver;

static const char *setting(rtl_tcp_receiver *r, const char *key) {
   return r->host.setting ? r->host.setting(r->host.user, key) : NULL;
}
static void note(rtl_tcp_receiver *r, const char *text) {
   if (r->host.status) {
      r->host.status(r->host.user, text);
   }
}
static bool parse_number(const char *s, uint64_t min, uint64_t max, uint64_t *out) {
   if (!s || !*s) {
      return false;
   }
   char *end = NULL;
   errno = 0;
   unsigned long long n = strtoull(s, &end, 10);
   if (errno || end == s || *end || n < min || n > max) {
      return false;
   }
   *out = n;
   return true;
}
static bool supported(const char *mode) {
   return mode && (!strcasecmp(mode, "AM") || !strcasecmp(mode, "NFM") || !strcasecmp(mode, "FM") || !strcasecmp(mode, "USB") || !strcasecmp(mode, "LSB") ||
                   !strcasecmp(mode, "CW"));
}
static uint32_t be32(const uint8_t *p) {
   return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
/* Keep a narrowband receiver off the RTL-SDR's zero-IF DC spike.
 * The rig VFO remains at frequency; the IQ source metadata describes
 * the actual hardware center. Both must be distinct for host DSP. */
static uint64_t rf_center(const rtl_tcp_receiver *r, uint64_t hz) {
   const uint64_t offset = 12500;
   if (hz + offset <= r->maximum) {
      return hz + offset;
   }
   if (hz >= r->minimum + offset) {
      return hz - offset;
   }
   return hz;
}
static bool command(rtl_tcp_receiver *r, uint8_t op, uint32_t arg) {
   if (!r->tcp || rr_transport_state(r->tcp) != RR_TRANSPORT_OPEN) {
      return false;
   }
   uint8_t bytes[5] = {op, (uint8_t)(arg >> 24), (uint8_t)(arg >> 16), (uint8_t)(arg >> 8), (uint8_t)arg};
   return rr_transport_send_message(r->tcp, bytes, sizeof(bytes)) == RR_TRANSPORT_OK;
}
static void state(rtl_tcp_receiver *r, bool available) {
   if (r->host.state) {
      r->host.state(r->host.user, available, r->frequency, r->mode);
   }
}
static void offline(rtl_tcp_receiver *r) {
   if (r->online) {
      state(r, false);
   }
   r->ready = r->online = false;
   r->offline = true;
   r->header_used = r->iq_used = 0;
}
static bool configure(rtl_tcp_receiver *r) {
   uint64_t center = rf_center(r, r->frequency);
   if (!command(r, 0x02, r->rate) || !command(r, 0x01, (uint32_t)center)) {
      return false;
   }
   r->center_hz = center;
   r->ready = true;
   r->offline = false;
   r->last_sample = mono_us();
   r->attempts = 0;
   /* rtl_tcp has no frequency readback/ACK. We expose the requested tuning
    * only, never claim independent hardware measurement. */
   if (r->host.metadata) {
      r->host.metadata(r->host.user, "tuning.confirmation", "command-only");
   }
   note(r, "rtl_tcp handshake accepted; waiting for the first actual IQ samples");
   return true;
}
static bool receive_stream(rtl_tcp_receiver *r, const void *data, size_t len) {
   if (!r || !data || len > 65536) {
      return false;
   }
   const uint8_t *src = data;
   while (len) {
      if (r->header_used < sizeof(r->header)) {
         size_t take = sizeof(r->header) - r->header_used;
         if (take > len) {
            take = len;
         }
         memcpy(r->header + r->header_used, src, take);
         r->header_used += take;
         src += take;
         len -= take;
         if (r->header_used == sizeof(r->header)) {
            if (memcmp(r->header, "RTL0", 4)) {
               note(r, "rtl_tcp refused an invalid handshake banner");
               return false;
            }
            /* Version-0 rtl_tcp: 12-byte header, network-endian tuner type
             * and gain-count. We do not infer tuning ranges from either. */
            (void)be32(r->header + 4);
            (void)be32(r->header + 8);
            if (r->tcp && !configure(r)) {
               return false;
            }
         }
         continue;
      }
      size_t take = RTL_IQ_BYTES - r->iq_used;
      if (take > len) {
         take = len;
      }
      memcpy(r->iq + r->iq_used, src, take);
      r->iq_used += take;
      src += take;
      len -= take;
      r->rx_bytes += take;
      if (r->iq_used == RTL_IQ_BYTES) {
         if (r->ready && r->host.iq) {
            r->host.iq(r->host.user, r->iq, RRP_BRIDGE_IQ_SAMPLES, r->rate, r->center_hz, RRP_BRIDGE_IQ_CU8);
         }
         r->iq_used = 0;
         r->last_sample = mono_us();
         if (r->ready && !r->online) {
            r->online = true;
            state(r, true);
            note(r, "rtl_tcp receiving IQ; upstream tuning is command-only");
         }
      }
   }
   return true;
}
static void tcp_event(rr_transport_t *transport, enum rr_transport_event event, rr_transport_channel_t *channel, const uint8_t *data, size_t len, void *user) {
   (void)transport;
   (void)channel;
   rtl_tcp_receiver *r = user;
   if (event == RR_TRANSPORT_EVENT_STREAM_DATA) {
      if (!receive_stream(r, data, len) && r->tcp) {
         rr_transport_close(r->tcp);
      }
   } else if (event == RR_TRANSPORT_EVENT_ERROR) {
      note(r, "rtl_tcp connection failed");
   } else if (event == RR_TRANSPORT_EVENT_CLOSE) {
      offline(r);
   }
}
static void *rtl_create(const rrp_sdr_host_t *host) {
   if (!host) {
      return NULL;
   }
   rtl_tcp_receiver *r = calloc(1, sizeof(*r));
   if (!r) {
      return NULL;
   }
   r->host = *host;
   r->rate = RTL_DEFAULT_RATE;
   r->port = RTL_DEFAULT_PORT;
   r->frequency = 100000000;
   r->minimum = 24000000;
   r->maximum = 1766000000;
   snprintf(r->mode, sizeof(r->mode), "NFM");
   return r;
}
static void rtl_destroy(void *instance) {
   rtl_tcp_receiver *r = instance;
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
   free(r);
}
static bool rtl_caps(void *instance, rrp_sdr_capabilities_t *out) {
   rtl_tcp_receiver *r = instance;
   if (!r || !out) {
      return false;
   }
   memset(out, 0, sizeof(*out));
   out->rx = true;
   out->rx_iq = true;
   /* The shared generic IQ slice supplies the 16k audio stream. */
   out->rx_audio = true;
   out->rx_waterfall = false;
   out->rx_min_hz = r->minimum;
   out->rx_max_hz = r->maximum;
   out->rx_modes = "AM NFM FM USB LSB CW";
   return true;
}
static bool rtl_start(void *instance) {
   rtl_tcp_receiver *r = instance;
   if (!r) {
      return false;
   }
   const char *host = setting(r, "host");
   if (!host || !*host || strlen(host) >= sizeof(r->hostname) ||
       strspn(host, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-") != strlen(host)) {
      return false;
   }
   snprintf(r->hostname, sizeof(r->hostname), "%s", host);
   uint64_t value = 0;
   const char *s = setting(r, "port");
   if (s && *s) {
      if (!parse_number(s, 1, 65535, &value)) {
         return false;
      }
      r->port = (unsigned)value;
   }
   s = setting(r, "sample-rate");
   if (!s || !*s) {
      s = setting(r, "sample_rate");
   }
   if (s && *s) {
      if (!parse_number(s, 225000, 3200000, &value)) {
         return false;
      }
      r->rate = (unsigned)value;
   }
   s = setting(r, "frequency");
   if (s && *s) {
      if (!parse_number(s, r->minimum, r->maximum, &value)) {
         return false;
      }
      r->frequency = value;
   }
   s = setting(r, "mode");
   if (s && *s) {
      if (!supported(s) || strlen(s) >= sizeof(r->mode)) {
         return false;
      }
      snprintf(r->mode, sizeof(r->mode), "%s", s);
   }
   r->started = true;
   r->offline = true;
   r->reconnect_at = 0;
   return true;
}
static void rtl_poll(void *instance) {
   rtl_tcp_receiver *r = instance;
   if (!r || !r->started || r->stopped) {
      return;
   }
   uint64_t now = mono_us();
   if (!r->tcp && now >= r->reconnect_at) {
      rr_tcp_client_options_t options = {.host = r->hostname, .port = (uint16_t)r->port, .tls = false};
      r->tcp = rr_transport_tcp_connect(&options, tcp_event, r);
      if (!r->tcp) {
         if (r->attempts < 6) {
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
         if (r->attempts < 6) {
            r->attempts++;
         }
         r->reconnect_at = now + (uint64_t)r->attempts * 3000000;
      } else if (r->ready && r->last_sample && now - r->last_sample > 10000000) {
         note(r, "rtl_tcp IQ stream stalled; reconnecting");
         rr_transport_close(r->tcp);
      }
   }
}
static bool rtl_tune(void *instance, uint64_t hz, const char *mode, char *output, size_t capacity) {
   rtl_tcp_receiver *r = instance;
   if (!r || !output || !capacity || !supported(mode) || hz < r->minimum || hz > r->maximum) {
      return false;
   }
   int n = snprintf(output, capacity, "rtl_tcp VFO=%llu mode=%s", (unsigned long long)hz, mode);
   return n > 0 && (size_t)n < capacity;
}
static bool rtl_set(void *instance, uint64_t request, uint64_t hz, const char *mode) {
   rtl_tcp_receiver *r = instance;
   if (!r || !r->online || !request || !supported(mode) || hz < r->minimum || hz > r->maximum) {
      return false;
   }
   uint64_t center = rf_center(r, hz);
   if (!command(r, 0x01, (uint32_t)center)) {
      return false;
   }
   r->center_hz = center;
   r->frequency = hz;
   snprintf(r->mode, sizeof(r->mode), "%s", mode);
   state(r, true);
   if (r->host.complete) {
      r->host.complete(r->host.user, request, true);
   }
   return true;
}
static bool rtl_receive(void *instance, const void *data, size_t len) {
   return receive_stream(instance, data, len);
}
static const rrp_sdr_driver_t rtl_driver = {.abi_version = RRP_SDR_ABI_VERSION,
                                            .name = "rtl_tcp",
                                            .create = rtl_create,
                                            .destroy = rtl_destroy,
                                            .capabilities = rtl_caps,
                                            .start = rtl_start,
                                            .poll = rtl_poll,
                                            .set_receiver = rtl_set,
                                            .tune = rtl_tune,
                                            .receive = rtl_receive};
rr_module_event_t modexports[] = {{0}};
bool rr_module_init(void) {
   return rrp_sdr_register(&rtl_driver);
}
void rr_module_shutdown(void) {
   rrp_sdr_unregister(&rtl_driver);
}
