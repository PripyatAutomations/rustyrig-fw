// SPDX-License-Identifier: GPL-2.0-only
#include <librrprotocol/bridge.sdr.h>
#include <librustyaxe/module.h>
#include "../rrsdr/rtl.h"
#include "../rrsdr/slice.h"
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <limits.h>

#define PCM_QUEUE 16384u
struct receiver {
   rrp_sdr_host_t host;
   rrsdr_rtl *rtl;
   rrsdr_slice *slice;
   pthread_mutex_t mutex;
   uint64_t center, hz, request;
   char mode[16];
   int16_t queue[PCM_QUEUE];
   unsigned head, count;
   bool online;
};
static const char *setting(struct receiver *r, const char *key) {
   return r->host.setting ? r->host.setting(r->host.user, key) : NULL;
}
static bool number(struct receiver *r, const char *key, long long def, long long low, long long high, long long *out) {
   const char *s = setting(r, key);
   char *end = NULL;
   errno = 0;
   long long v = s && *s ? strtoll(s, &end, 10) : def;
   if (errno || (end && *end) || v < low || v > high) {
      return false;
   }
   *out = v;
   return true;
}
static void *create(const rrp_sdr_host_t *host) {
   struct receiver *r = calloc(1, sizeof(*r));
   if (!r) {
      return NULL;
   }
   r->host = *host;
   if (pthread_mutex_init(&r->mutex, NULL)) {
      free(r);
      return NULL;
   }
   long long center;
   if (!number(r, "center", 145700000, 1000000, UINT32_MAX - 1000000u, &center)) {
      pthread_mutex_destroy(&r->mutex);
      free(r);
      return NULL;
   }
   r->center = (uint64_t)center;
   return r;
}
static void destroy(void *instance) {
   struct receiver *r = instance;
   if (!r) {
      return;
   }
   rrsdr_rtl_close(r->rtl);
   rrsdr_slice_destroy(r->slice);
   pthread_mutex_destroy(&r->mutex);
   free(r);
}
static bool capabilities(void *instance, rrp_sdr_capabilities_t *out) {
   struct receiver *r = instance;
   *out = (rrp_sdr_capabilities_t){.rx = true, .rx_audio = true, .rx_min_hz = r->center - 1000000, .rx_max_hz = r->center + 1000000, .rx_modes = "AM NFM"};
   return true;
}
/* No bridge IPC callbacks on the USB thread. Queue bounded PCM for poll(). */
static void iq(void *user, const uint8_t *data, size_t n) {
   struct receiver *r = user;
   pthread_mutex_lock(&r->mutex);
   while (n) {
      size_t chunk = n > 8192 ? 8192 : n;
      int16_t pcm[56];
      size_t count = rrsdr_slice_process(r->slice, data, chunk, pcm, 56);
      for (size_t i = 0; i < count; i++) {
         if (r->count == PCM_QUEUE) {
            r->head = (r->head + 1) % PCM_QUEUE;
            r->count--;
         }
         r->queue[(r->head + r->count) % PCM_QUEUE] = pcm[i];
         r->count++;
      }
      data += 2 * chunk;
      n -= chunk;
   }
   pthread_mutex_unlock(&r->mutex);
}
static bool start(void *instance) {
   struct receiver *r = instance;
   long long hz, ppm, gain;
   if (!number(r, "frequency", r->center, r->center - 1000000, r->center + 1000000, &hz) || !number(r, "ppm", 0, -1000, 1000, &ppm) ||
       !number(r, "gain-tenths", -1, -1, 1000, &gain)) {
      return false;
   }
   const char *mode = setting(r, "mode");
   if (!mode || !*mode) {
      mode = "NFM";
   }
   r->slice = rrsdr_slice_create(hz - (long long)r->center, mode);
   if (!r->slice) {
      return false;
   }
   r->hz = hz;
   snprintf(r->mode, sizeof(r->mode), "%s", mode);
   r->rtl = rrsdr_rtl_open(setting(r, "serial"), r->center, ppm, gain, iq, r);
   if (!r->rtl) {
      if (r->host.status) {
         r->host.status(r->host.user, "RTL-SDR open/configuration failed");
      }
      return false;
   }
   return true;
}
static bool set_receiver(void *instance, uint64_t request, uint64_t hz, const char *mode) {
   struct receiver *r = instance;
   if (!r->online || !request || r->request || hz < r->center - 1000000 || hz > r->center + 1000000) {
      return false;
   }
   pthread_mutex_lock(&r->mutex);
   bool ok = rrsdr_slice_tune(r->slice, (int64_t)hz - (int64_t)r->center, mode);
   if (ok) {
      r->head = r->count = 0;
      r->hz = hz;
      snprintf(r->mode, sizeof(r->mode), "%s", mode);
      r->request = request;
   }
   pthread_mutex_unlock(&r->mutex);
   return ok;
}
static void poll_receiver(void *instance) {
   struct receiver *r = instance;
   bool running = rrsdr_rtl_running(r->rtl);
   int16_t pcm[1024];
   unsigned count = 0;
   pthread_mutex_lock(&r->mutex);
   while (count < 1024 && r->count) {
      pcm[count++] = r->queue[r->head];
      r->head = (r->head + 1) % PCM_QUEUE;
      r->count--;
   }
   pthread_mutex_unlock(&r->mutex);
   if ((running && count && !r->online) || (!running && r->online)) {
      r->online = running;
      if (r->host.state) {
         r->host.state(r->host.user, running, r->hz, r->mode);
      }
   }
   if (r->request) {
      if (running && r->host.state) {
         r->host.state(r->host.user, true, r->hz, r->mode);
      }
      if (r->host.complete) {
         r->host.complete(r->host.user, r->request, running);
      }
      r->request = 0;
   }
   if (running && count && r->host.audio_pcm16) {
      r->host.audio_pcm16(r->host.user, pcm, count, RRSDR_AUDIO_RATE);
   }
}
static const rrp_sdr_driver_t driver = {.abi_version = RRP_SDR_ABI_VERSION,
                                        .name = "rtlsdr",
                                        .create = create,
                                        .destroy = destroy,
                                        .capabilities = capabilities,
                                        .start = start,
                                        .poll = poll_receiver,
                                        .set_receiver = set_receiver};
rr_module_event_t modexports[] = {{0}};
bool rr_module_init(void) {
   return rrp_sdr_register(&driver);
}
void rr_module_shutdown(void) {
   rrp_sdr_unregister(&driver);
}
