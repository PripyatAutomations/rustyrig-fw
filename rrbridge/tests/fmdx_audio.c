// SPDX-License-Identifier: GPL-2.0-only
/* Exercise bounded, nonblocking FM-DX MP3 decoder queue and PCM carry. */
#include "../module.fmdx.c"
#include <assert.h>
#include <stdio.h>
long long mono_us(void) { return 123456LL; }
static int16_t received[8];
static size_t received_n;
static void sample(void *unused, const int16_t *pcm, size_t frames, unsigned rate) {
   (void)unused;
   assert(rate == FMDX_RATE && received_n + frames <= 8);
   memcpy(received + received_n, pcm, frames * sizeof(*pcm));
   received_n += frames;
}
int main(void) {
   int p[2];
   assert(pipe(p) == 0);
   assert(fcntl(p[1], F_SETFL, O_NONBLOCK) == 0);
   fmdx_receiver r = {.decoder_in=p[1],.decoder_out=-1};
   uint8_t data[90000];
   for (size_t i=0;i<sizeof(data);i++) data[i]=(uint8_t)i;
   decoder_queue(&r,data,sizeof(data));
   assert(r.pending_len == sizeof(data) && r.pending_pos < r.pending_len);
   size_t drained=0;
   uint8_t tmp[4096];
   while (drained < sizeof(data)) {
      ssize_t n=read(p[0],tmp,sizeof(tmp));
      assert(n>0);
      for (ssize_t i=0;i<n;i++) assert(tmp[i] == (uint8_t)(drained+(size_t)i));
      drained+=(size_t)n;
      decoder_flush(&r);
   }
   assert(r.pending_len==0 && r.pending_pos==0 && !r.dropped_packets);
   close(p[0]);close(p[1]);
   assert(pipe(p)==0);
   assert(fcntl(p[0], F_SETFL, O_NONBLOCK)==0);
   r.decoder_in=-1; r.decoder_out=p[0];
   r.host.audio_pcm16=sample;
   uint8_t head[]={1};
   assert(write(p[1],head,sizeof(head))==1);
   pcm_poll(&r);
   assert(r.pcm_tail_valid && received_n==0);
   uint8_t tail[]={2,3,4};
   assert(write(p[1],tail,sizeof(tail))==3);
   pcm_poll(&r);
   assert(!r.pcm_tail_valid && received_n==2);
   assert(received[0]==0x0201 && received[1]==0x0403);
   close(p[0]);close(p[1]);
   fmdx_receiver timeout = {.audio=(rr_transport_t *)1,.online=false,.deadline=1000000};
   assert(!fmdx_audio_stalled(&timeout,900000));
   assert(fmdx_audio_stalled(&timeout,1000001));
   timeout.online=true; timeout.last_audio=1000000;
   assert(!fmdx_audio_stalled(&timeout,16000000));
   assert(fmdx_audio_stalled(&timeout,16000001));
   timeout.audio=NULL;
   assert(!fmdx_audio_stalled(&timeout,UINT64_MAX));
   puts("PASS: FM-DX decoder queue, partial PCM, stalled receive detection");
   return 0;
}
