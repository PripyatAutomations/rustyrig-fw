// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// Offline protocol/ABI smoke test; no public receiver is contacted.
#include <librrprotocol/bridge.sdr.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern bool rr_module_init(void);
extern void rr_module_shutdown(void);

static unsigned chunks, samples, rate, states;
static int16_t last_pcm[16];

static void pcm(void *user, const int16_t *data, size_t count, uint32_t hz) {
   (void)user;
   chunks++;
   samples += (unsigned)count;
   rate = hz;
   if (count <= 16u) {
      memcpy(last_pcm, data, count * sizeof(*data));
   }
}
static void state(void *user, bool online, uint64_t hz, const char *mode) {
   (void)user;
   (void)hz;
   (void)mode;
   states += online ? 1u : 0u;
}
static void status(void *user, const char *message) {
   (void)user;
   assert(message);
}
static const char *setting(void *user, const char *key) {
   (void)user;
   if (!strcmp(key, "host")) {
      return "example.invalid";
   }
   if (!strcmp(key, "port")) {
      return "8073";
   }
   if (!strcmp(key, "secure")) {
      return "true";
   }
   if (!strcmp(key, "mode")) {
      return "USB";
   }
   return NULL;
}
int main(void) {
   assert(rr_module_init());
   const rrp_sdr_driver_t *d = rrp_sdr_find("openwebrx");
   assert(d && d->abi_version == RRP_SDR_ABI_VERSION);
   rrp_sdr_host_t callbacks = {.audio_pcm16 = pcm, .state = state, .status = status, .setting = setting};
   void *r = d->create(&callbacks);
   assert(r);
   rrp_sdr_capabilities_t caps = {0};
   assert(d->capabilities(r, &caps));
   assert(caps.rx && caps.rx_audio && caps.rx_waterfall && !caps.tx);
   assert(d->start(r));
   char tune[120];
   assert(d->tune(r, 14200000, "USB", tune, sizeof(tune)));
   assert(!d->tune(r, 14200000, "bogus", tune, sizeof(tune)));

   const char *config =
      "{\"type\":\"config\",\"value\":{\"center_freq\":14200000,\"samp_rate\":200000,\"audio_compression\":\"none\",\"fft_compression\":\"none\"}}";
   assert(d->receive(r, config, strlen(config)));
   assert(d->tune(r, 14201000, "USB", tune, sizeof(tune)));
   assert(!d->tune(r, 14500000, "USB", tune, sizeof(tune)));
   const uint8_t pcm_frame[] = {2, 0x34, 0x12, 0xcc, 0xed, 0, 0};
   assert(d->receive(r, pcm_frame, sizeof(pcm_frame)));
   assert(chunks == 1 && samples == 3 && rate == 12000);
   assert(last_pcm[0] == 0x1234 && last_pcm[1] == (int16_t)0xedcc);

   const char *compressed = "{\"type\":\"config\",\"value\":{\"audio_compression\":\"adpcm\"}}";
   assert(d->receive(r, compressed, strlen(compressed)));
   const uint8_t adpcm[] = {2, 'S', 'Y', 'N', 'C', 0, 0, 0, 0, 0x11, 0x22, 0x33};
   assert(d->receive(r, adpcm, sizeof(adpcm)));
   assert(chunks == 2 && samples == 9 && rate == 12000);
   /* A partial sync marker must not produce garbage audio. */
   const uint8_t partial[] = {2, 'S', 'Y'};
   assert(d->receive(r, partial, sizeof(partial)));
   assert(chunks == 2);
   assert(!d->receive(r, "", 0));
   d->destroy(r);
   rr_module_shutdown();
   assert(rrp_sdr_find("openwebrx") == NULL);
   puts("openwebrx bridge offline protocol tests: OK");
   return 0;
}
