// SPDX-License-Identifier: GPL-2.0-only
/* Standalone SpyServer binary-wire fixture; no network or real SDR. */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <librrprotocol/bridge.sdr.h>
#include <librustyaxe/transport.tcp.h>
#include "../module.spyserver.c"

static unsigned calls, samples, online, negotiated_rate;
static uint64_t received_center;
static int16_t first_sample;
static void on_iq(void *user, const void *data, size_t n, uint32_t rate, uint64_t center, unsigned fmt) {
   (void)user;
   assert(fmt == RRP_BRIDGE_IQ_CU8);
   const uint8_t *sample = data;
   first_sample = sample[0];
   samples += (unsigned)n;
   negotiated_rate = rate;
   received_center = center;
}
static void on_state(void *user, bool connected, uint64_t hz, const char *mode) {
   (void)user;
   (void)mode;
   assert(hz == 7100000);
   if (connected) {
      online++;
   }
}
static const char *option(void *user, const char *key) {
   (void)user;
   (void)key;
   return NULL;
}
long long mono_us(void) {
   return 1000000;
}
bool rrp_sdr_register(const rrp_sdr_driver_t *d) {
   (void)d;
   return true;
}
void rrp_sdr_unregister(const rrp_sdr_driver_t *d) {
   (void)d;
}
enum rr_transport_state rr_transport_state(const rr_transport_t *t) {
   (void)t;
   return RR_TRANSPORT_OPEN;
}
int rr_transport_send_message(rr_transport_t *t, const void *body, size_t len) {
   (void)t;
   (void)body;
   assert(len == 16 || len > 8);
   calls++;
   return RR_TRANSPORT_OK;
}
int rr_transport_poll(rr_transport_t *t, int timeout) {
   (void)t;
   (void)timeout;
   return 0;
}
void rr_transport_close(rr_transport_t *t) {
   (void)t;
}
void rr_transport_tcp_release(rr_transport_t *t) {
   (void)t;
}
rr_transport_t *rr_transport_tcp_connect(const rr_tcp_client_options_t *o, rr_transport_callback_t cb, void *user) {
   (void)o;
   (void)cb;
   (void)user;
   return NULL;
}

static void send_message(spy_receiver *r, uint32_t type, const uint8_t *data, size_t size) {
   uint8_t header[20] = {0};
   put32(header, SPY_VERSION);
   put32(header + 4, type);
   put32(header + 8, type == 100 ? 1 : 0);
   put32(header + 12, 10);
   put32(header + 16, (uint32_t)size);
   assert(receive_stream(r, header, 7));
   assert(receive_stream(r, header + 7, 13));
   for (size_t i = 0; i < size;) {
      size_t n = size - i > 127 ? 127 : size - i;
      assert(receive_stream(r, data + i, n));
      i += n;
   }
}
int main(void) {
   rrp_sdr_host_t callbacks = {.iq = on_iq, .state = on_state, .setting = option};
   spy_receiver *r = spy_create(&callbacks);
   assert(r);
   r->tcp = (rr_transport_t *)(uintptr_t)1;
   uint8_t device[48] = {0};
   put32(device, 2);          /* Airspy HF */
   put32(device + 8, 384000); /* maximum sample clock */
   put32(device + 16, 4);     /* 0..4 decimation */
   put32(device + 28, 1000000);
   put32(device + 32, 30000000);
   put32(device + 40, 0); /* min decimation */
   send_message(r, SPY_MSG_DEVICE_INFO, device, sizeof(device));
   assert(r->device_info && !r->configured && !online);
   uint8_t sync[36] = {0};
   put32(sync, 1); /* remote control permitted */
   put32(sync + 12, 7100000);
   put32(sync + 20, 1000000);
   put32(sync + 24, 30000000);
   send_message(r, SPY_MSG_CLIENT_SYNC, sync, sizeof(sync));
   assert(r->configured && r->decimation == 1 && r->sample_rate == 192000 && calls == 5);
   uint8_t iq[2 * RRP_BRIDGE_IQ_SAMPLES];
   memset(iq, 128, sizeof(iq));
   iq[0] = 190;
   send_message(r, SPY_MSG_UINT8_IQ, iq, sizeof(iq));
   assert(online == 1 && samples == RRP_BRIDGE_IQ_SAMPLES);
   assert(negotiated_rate == 192000 && received_center == 7100000);
   assert(first_sample == 190);
   assert(!receive_stream(r, "\xff\xff\xff\xff", 4) || r->header_used == 4);
   r->tcp = NULL;
   spy_destroy(r);
   puts("PASS: fragmented SpyServer headers, device/sync negotiation, IQ rate and first samples");
   return 0;
}
