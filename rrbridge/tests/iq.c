// SPDX-License-Identifier: GPL-2.0-only
#include <rrbridge/iq.dsp.h>
#include <librrprotocol/bridge.iq.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(void) {
   int sockets[2] = {-1, -1};
   assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sockets) == 0);
   uint8_t samples[2 * RRP_BRIDGE_IQ_SAMPLES];
   for (unsigned i = 0; i < RRP_BRIDGE_IQ_SAMPLES; i++) {
      double t = (double)i / 240000.0;
      double amplitude = 0.5 + 0.4 * sin(2 * 3.141592653589793 * 1000.0 * t);
      unsigned v = (unsigned)(127.5 + amplitude * 100);
      samples[2 * i] = (uint8_t)v;
      samples[2 * i + 1] = 128;
   }
   assert(rrp_bridge_iq_sample_size(RRP_BRIDGE_IQ_CU8) == 2);
   assert(rrp_bridge_iq_sample_size(RRP_BRIDGE_IQ_CS16) == 4);
   assert(rrp_bridge_iq_sample_size(RRP_BRIDGE_IQ_CF32) == 8);
   assert(rrp_bridge_iq_sample_size(0) == 0);
   assert(rrp_bridge_iq_send(sockets[0], samples, RRP_BRIDGE_IQ_SAMPLES, 240000, 100000000, RRP_BRIDGE_IQ_CU8, 55) == 1);
   rrp_bridge_iq_frame_t frame = {0};
   assert(rrp_bridge_iq_recv(sockets[1], &frame) == 1);
   assert(frame.rate == 240000 && frame.center_hz == 100000000 && frame.format == RRP_BRIDGE_IQ_CU8 && frame.sequence == 55 &&
          frame.count == RRP_BRIDGE_IQ_SAMPLES);
   assert(!memcmp(frame.samples, samples, sizeof(samples)));
   rr_bridge_iq_dsp_t dsp = {0};
   assert(rr_bridge_iq_dsp_configure(&dsp, frame.rate, frame.center_hz, 100000000, "AM"));
   int16_t pcm[RRP_BRIDGE_IQ_SAMPLES];
   size_t n = rr_bridge_iq_dsp_process(&dsp, &frame, pcm, RRP_BRIDGE_IQ_SAMPLES);
   assert(n > 0 && n < 256);
   assert(!rr_bridge_iq_dsp_configure(&dsp, 240000, 100000000, 100400000, "AM"));
   assert(!rr_bridge_iq_dsp_configure(&dsp, 240000, 100000000, 100000000, "INVALID"));
   assert(rrp_bridge_iq_send(sockets[0], samples, RRP_BRIDGE_IQ_SAMPLES + 1, 240000, 100000000, RRP_BRIDGE_IQ_CU8, 1) == -1);
   assert(rrp_bridge_iq_send(sockets[0], samples, 1, 240000, 100000000, 99, 1) == -1);
   assert(send(sockets[0], "invalid", 7, 0) == 7);
   assert(rrp_bridge_iq_recv(sockets[1], &frame) == -1);
   close(sockets[0]);
   close(sockets[1]);
   puts("PASS: typed and bounded IQ transport, malformed frame rejection, shared demodulation");
   return 0;
}
