// SPDX-License-Identifier: GPL-2.0-only
#include "rtl.h"
#include "slice.h"
#include <rtl-sdr.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>

struct rrsdr_rtl {
   rtlsdr_dev_t *dev;
   pthread_t thread;
   atomic_bool running, exited;
   rrsdr_iq_fn callback;
   void *user;
};
static void samples(unsigned char *buf, uint32_t len, void *user) {
   rrsdr_rtl *r = user;
   if (atomic_load(&r->running)) {
      r->callback(r->user, buf, len / 2);
   }
}
static void *reader(void *user) {
   rrsdr_rtl *r = user;
   if (atomic_load(&r->running)) {
      rtlsdr_read_async(r->dev, samples, r, 0, 16384);
   }
   atomic_store(&r->running, false);
   atomic_store(&r->exited, true);
   return NULL;
}
rrsdr_rtl *rrsdr_rtl_open(const char *serial, uint32_t center, int ppm, int gain, rrsdr_iq_fn fn, void *user) {
   if (!fn || !serial || !*serial) {
      return NULL;
   }
   int index = rtlsdr_get_index_by_serial(serial);
   if (index < 0) {
      return NULL;
   }
   rrsdr_rtl *r = calloc(1, sizeof(*r));
   if (!r) {
      return NULL;
   }
   if (rtlsdr_open(&r->dev, (uint32_t)index) < 0 || rtlsdr_set_sample_rate(r->dev, RRSDR_INPUT_RATE) < 0 || rtlsdr_set_center_freq(r->dev, center) < 0 ||
       (ppm && rtlsdr_set_freq_correction(r->dev, ppm) < 0) || rtlsdr_set_tuner_gain_mode(r->dev, gain >= 0) < 0 ||
       (gain >= 0 && rtlsdr_set_tuner_gain(r->dev, gain) < 0) || rtlsdr_reset_buffer(r->dev) < 0) {
      if (r->dev) {
         rtlsdr_close(r->dev);
      }
      free(r);
      return NULL;
   }
   r->callback = fn;
   r->user = user;
   atomic_init(&r->running, true);
   atomic_init(&r->exited, false);
   if (pthread_create(&r->thread, NULL, reader, r)) {
      rtlsdr_close(r->dev);
      free(r);
      return NULL;
   }
   return r;
}
bool rrsdr_rtl_running(rrsdr_rtl *r) {
   return r && atomic_load(&r->running);
}
void rrsdr_rtl_close(rrsdr_rtl *r) {
   if (!r) {
      return;
   }
   atomic_store(&r->running, false);
   /* cancel_async can race startup; retry until the worker has exited. */
   while (!atomic_load(&r->exited)) {
      rtlsdr_cancel_async(r->dev);
      nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
   }
   pthread_join(r->thread, NULL);
   rtlsdr_close(r->dev);
   free(r);
}
