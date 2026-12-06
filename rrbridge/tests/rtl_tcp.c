// SPDX-License-Identifier: GPL-2.0-only
/* Offline fragmented rtl_tcp handshake/IQ test with fake transport. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <librrprotocol/bridge.sdr.h>
#include <librustyaxe/transport.tcp.h>
#include "../module.rtl_tcp.c"
static unsigned commands, iq_frames, online, ack;
static uint32_t observed_rate;
static uint64_t center;
static void on_iq(void *user, const void *bytes, size_t count, uint32_t rate, uint64_t hz, unsigned format) {
   (void)user;
   assert(bytes && count == RRP_BRIDGE_IQ_SAMPLES);
   assert(format == RRP_BRIDGE_IQ_CU8);
   iq_frames++;
   observed_rate = rate;
   center = hz;
}
static void on_state(void *user, bool is_online, uint64_t hz, const char *mode) {
   (void)user;
   (void)hz;
   (void)mode;
   if (is_online) {
      online++;
   }
}
static void on_result(void *user, uint64_t id, bool success) {
   (void)user;
   assert(id == 4 && success);
   ack++;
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
int rr_transport_send_message(rr_transport_t *t, const void *data, size_t len) {
   (void)t;
   const uint8_t *p = data;
   assert(p && len == 5 && (p[0] == 1 || p[0] == 2));
   commands++;
   return RR_TRANSPORT_OK;
}
int rr_transport_poll(rr_transport_t *t, int n) {
   (void)t;
   (void)n;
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

int main(void) {
   rrp_sdr_host_t host = {.iq = on_iq, .state = on_state, .complete = on_result};
   rtl_tcp_receiver *r = rtl_create(&host);
   assert(r);
   r->tcp = (rr_transport_t *)(uintptr_t)1;
   uint8_t handshake[12] = {'R', 'T', 'L', '0', 0, 0, 0, 1, 0, 0, 0, 8};
   assert(receive_stream(r, handshake, 3));
   assert(receive_stream(r, handshake + 3, 9));
   assert(r->ready && !r->online && commands == 2 && online == 0);
   uint8_t iq[2 * RRP_BRIDGE_IQ_SAMPLES];
   memset(iq, 128, sizeof(iq));
   assert(receive_stream(r, iq, 111));
   assert(!iq_frames);
   assert(receive_stream(r, iq + 111, sizeof(iq) - 111));
   assert(iq_frames == 1 && observed_rate == 240000 && center == 100012500 && online == 1 && r->online);
   assert(rtl_set(r, 4, 101000000, "AM"));
   assert(commands == 3 && ack == 1 && r->frequency == 101000000 && r->center_hz == 101012500);
   r->tcp = NULL;
   rtl_destroy(r);
   r = rtl_create(&host);
   assert(r);
   assert(!receive_stream(r, "WRONG HEADER!", 12));
   rtl_destroy(r);
   puts("PASS: rtl_tcp fragmented header, CU8 stream, tuning command and malformed peer rejection");
   return 0;
}
