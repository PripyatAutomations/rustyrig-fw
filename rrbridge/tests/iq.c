// SPDX-License-Identifier: GPL-2.0-only
#include <rrbridge/iq.dsp.h>
#include <rrclient/iq.split.h>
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
   rr_iq_split_frame_t split = {0};
   assert(rr_iq_split(&frame, &split));
   assert(split.count == frame.count && split.rate == frame.rate &&
          split.sequence == frame.sequence && split.center_hz == frame.center_hz);
   rr_iq_component_view_t i_view = {0}, q_view = {0};
   assert(rr_iq_split_component(&split, RR_IQ_COMPONENT_I, &i_view));
   assert(rr_iq_split_component(&split, RR_IQ_COMPONENT_Q, &q_view));
   assert(i_view.samples == split.i && q_view.samples == split.q);
   assert(i_view.sequence == q_view.sequence && i_view.count == q_view.count &&
          i_view.rate == q_view.rate && i_view.center_hz == q_view.center_hz);
   assert(!rr_iq_split_component(&split, (rr_iq_component_t)9, &i_view));
   for (unsigned i = 0; i < frame.count; i++) {
      assert(fabsf(split.i[i] - ((float)samples[2 * i] - 127.5f) / 128.0f) < 0.00001f);
      assert(fabsf(split.q[i] - ((float)samples[2 * i + 1] - 127.5f) / 128.0f) < 0.00001f);
   }
   rrp_bridge_iq_frame_t alternate = {.count = 1, .rate = 48000, .center_hz = 100000000, .format = RRP_BRIDGE_IQ_CS16};
   alternate.samples[0] = 0x00;
   alternate.samples[1] = 0x40; /* I = +0.5 */
   alternate.samples[2] = 0x00;
   alternate.samples[3] = 0xc0; /* Q = -0.5 */
   assert(rr_iq_split(&alternate, &split) && split.i[0] == 0.5f && split.q[0] == -0.5f);
   alternate.format = RRP_BRIDGE_IQ_CF32;
   float components[2] = {0.25f, -0.75f};
   memcpy(alternate.samples, components, sizeof(components));
   assert(rr_iq_split(&alternate, &split) && split.i[0] == 0.25f && split.q[0] == -0.75f);
   alternate.count = 0;
   assert(!rr_iq_split(&alternate, &split));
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
