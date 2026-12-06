// SPDX-License-Identifier: GPL-2.0-only
#include "owner.h"
#include "slice.h"
#include "graph.h"
#include <pthread.h>
#include <stdlib.h>

struct rrsdr_owner {
   uint32_t center;
   rrsdr_iq_graph_t graph;
   pthread_mutex_t lock;
   rrsdr_slice *slices[RRSDR_MAX_SLICES];
   rrsdr_pcm_fn output;
   void *user;
};
rrsdr_owner *rrsdr_owner_create(uint32_t center, rrsdr_pcm_fn output, void *user) {
   if (!output || center < 1000000u || center > UINT32_MAX - 1000000u) {
      return NULL;
   }
   rrsdr_owner *o = calloc(1, sizeof(*o));
   if (!o) {
      return NULL;
   }
   if (pthread_mutex_init(&o->lock, NULL)) {
      free(o);
      return NULL;
   }
   o->center = center;
   rrsdr_iq_graph_init(&o->graph, center, RRSDR_INPUT_RATE);
   o->output = output;
   o->user = user;
   return o;
}
bool rrsdr_owner_add(rrsdr_owner *o, unsigned slot, uint32_t hz, const char *mode) {
   if (!o || slot >= RRSDR_MAX_SLICES || !rrsdr_iq_graph_tune_valid(&o->graph, hz)) {
      return false;
   }
   pthread_mutex_lock(&o->lock);
   if (!o->slices[slot]) {
      o->slices[slot] = rrsdr_slice_create((int64_t)hz - o->center, mode);
      bool ok = o->slices[slot] != NULL;
      if (ok) {
         rrsdr_iq_graph_link(&o->graph, slot, true);
         rrsdr_iq_graph_vfo_link(&o->graph, slot, true);
         rrsdr_iq_graph_vfo_set(&o->graph, slot, hz);
      }
      pthread_mutex_unlock(&o->lock);
      return ok;
   }
   pthread_mutex_unlock(&o->lock);
   return false;
}
bool rrsdr_owner_tune(rrsdr_owner *o, unsigned slot, uint32_t hz, const char *mode) {
   if (!o || slot >= RRSDR_MAX_SLICES || !rrsdr_iq_graph_tune_valid(&o->graph, hz)) {
      return false;
   }
   pthread_mutex_lock(&o->lock);
   bool ok = o->slices[slot] && rrsdr_iq_graph_connected(&o->graph, slot) && rrsdr_slice_tune(o->slices[slot], (int64_t)hz - o->center, mode);
   if (ok) {
      ok = rrsdr_iq_graph_vfo_set(&o->graph, slot, hz);
   }
   pthread_mutex_unlock(&o->lock);
   return ok;
}
void rrsdr_owner_remove(rrsdr_owner *o, unsigned slot) {
   if (!o || slot >= RRSDR_MAX_SLICES) {
      return;
   }
   pthread_mutex_lock(&o->lock);
   rrsdr_iq_graph_link(&o->graph, slot, false);
   rrsdr_iq_graph_vfo_link(&o->graph, slot, false);
   o->graph.frequency_hz[slot] = 0;
   rrsdr_slice_destroy(o->slices[slot]);
   o->slices[slot] = NULL;
   pthread_mutex_unlock(&o->lock);
}
/* Called by a single DSP worker, not concurrently by USB callbacks.
 * Output callbacks must be nonblocking and must not reenter the owner. */
void rrsdr_owner_feed(rrsdr_owner *o, const uint8_t *iq, size_t count) {
   if (!o || !iq) {
      return;
   }
   while (count) {
      size_t n = count > 8192 ? 8192 : count;
      pthread_mutex_lock(&o->lock);
      for (unsigned i = 0; i < RRSDR_MAX_SLICES; i++) {
         if (!o->slices[i] || !rrsdr_iq_graph_connected(&o->graph, i)) {
            continue;
         }
         int16_t pcm[56];
         size_t frames = rrsdr_slice_process(o->slices[i], iq, n, pcm, 56);
         if (frames) {
            o->output(o->user, i, pcm, frames);
         }
      }
      pthread_mutex_unlock(&o->lock);
      iq += 2 * n;
      count -= n;
   }
}
void rrsdr_owner_destroy(rrsdr_owner *o) {
   if (!o) {
      return;
   }
   for (unsigned i = 0; i < RRSDR_MAX_SLICES; i++) {
      rrsdr_owner_remove(o, i);
   }
   pthread_mutex_destroy(&o->lock);
   free(o);
}
