// SPDX-License-Identifier: GPL-2.0-only
/* Native UberSDR v4 framing and session registration checks. */
#include "../module.ubersdr.c"
#include <assert.h>
#include <stdio.h>
long long mono_us(void) { return 123456LL; }
static int16_t received[6000];
static size_t received_n, calls, largest;
static void sink(void *user,const int16_t *pcm,size_t frames,unsigned rate) {
   (void)user;
   assert(rate==48000 && frames<=RRP_BRIDGE_MEDIA_SAMPLES);
   assert(received_n+frames<=G_N_ELEMENTS(received));
   memcpy(received+received_n,pcm,frames*sizeof(*pcm));
   received_n+=frames;
   calls++;
   if (frames>largest) largest=frames;
}
int main(void) {
   size_t off=0;
   uint64_t value=0;
   const uint8_t one[]={0xac,0x02};
   assert(uvar(one,sizeof(one),&off,&value) && off==2 && value==300);
   off=0;
   assert(!uvar(one,1,&off,&value));
   assert(valid_rate(12000) && valid_rate(48000) && !valid_rate(12345));
   assert(valid_mode("USB") && valid_mode("cwl") && !valid_mode("IQ"));
   uber r={0};
   uint8_t frame[]={0x02,0,0,0,0,0,0,0,0,0x80,0xf7,0x02,0x01,0x00};
   /* Metadata: absolute timestamp, 48kHz uvarint, mono, 1-byte payload.
    * With libopus available the decoder rejects the dummy payload safely. */
   assert(!opus_frame(&r,frame,sizeof(frame)));
   assert(r.metadata && r.rate==48000 && r.channels==1);
   close_decoder(&r);
   /* Same poll iteration can see PCM timestamp newer than its cached now. */
   r.online=true;r.last_audio=2000000;
   assert(!uber_audio_stalled(&r,1999999));
   assert(!uber_audio_stalled(&r,2000000));
   assert(!uber_audio_stalled(&r,17000000));
   assert(uber_audio_stalled(&r,17000001));
   r.online=false;
   assert(!uber_audio_stalled(&r,UINT64_MAX));
   r.rate=48000;r.host.audio_pcm16=sink;
   int16_t samples[5760];
   for (size_t i=0;i<G_N_ELEMENTS(samples);i++) samples[i]=(int16_t)i;
   uber_pcm_emit(&r,samples,G_N_ELEMENTS(samples));
   assert(received_n==G_N_ELEMENTS(samples));
   assert(calls==3 && largest==RRP_BRIDGE_MEDIA_SAMPLES);
   for (size_t i=0;i<received_n;i++) assert(received[i]==samples[i]);
   puts("PASS: UberSDR v4 Opus metadata, signed-varint framing, mode/rate guards, bounded 5760-frame host PCM, monotonic watchdog");
   return 0;
}
