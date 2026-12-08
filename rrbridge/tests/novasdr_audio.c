// SPDX-License-Identifier: GPL-2.0-only
/* Unit tests for the native NovaSDR IMA ADPCM decoder and frame validation. */
#include "../module.novasdr.c"
#include <assert.h>
#include <stdio.h>
/* Standalone parser tests should not link the entire audio runtime. */
long long mono_us(void) { return 123456LL; }
static unsigned frames;
static unsigned sample_rate_seen;
static size_t sample_count, total_samples, largest_packet;
static void pcm(void *unused,const int16_t *data,size_t samples,unsigned rate) {
   (void)unused;
   assert(data && samples && rate);
   frames++;
   sample_rate_seen=rate;
   sample_count=samples;
   total_samples+=samples;
   if (samples>largest_packet) largest_packet=samples;
   assert(samples<=RRP_BRIDGE_MEDIA_SAMPLES);
}
int main(void) {
   int16_t pcm_out[8]={0};
   const uint8_t valid[]={0,0,0,0,3,0,0x11};
   assert(adpcm_decode(valid,sizeof(valid),pcm_out,8)==3);
   assert(pcm_out[0]==0 && pcm_out[1]>0 && pcm_out[2]>pcm_out[1]);
   assert(adpcm_decode(valid,sizeof(valid)-1,pcm_out,8)==0);
   const uint8_t invalid_index[]={0,0,89,0,3,0,0x11};
   assert(adpcm_decode(invalid_index,sizeof(invalid_index),pcm_out,8)==0);
   const uint8_t limited[]={0,0,0,0,9,0,0x11};
   assert(adpcm_decode(limited,sizeof(limited),pcm_out,8)==0);
   nova r={0};
   r.sample_rate=12000;
   r.host.audio_pcm16=pcm;
   uint8_t packet[38+2+sizeof(valid)+2]={0};
   memcpy(packet,"NSDA",4);
   packet[4]=2;
   packet[5]=1;
   packet[36]=1;
   packet[38]=(uint8_t)sizeof(valid);
   memcpy(packet+40,valid,sizeof(valid));
   packet[sizeof(packet)-2]=0xbb;
   packet[sizeof(packet)-1]=0xaa;
   audio_packet(&r,packet,sizeof(packet));
   assert(frames==1 && sample_count==3 && sample_rate_seen==12000);
   /* Emulate a 120 ms 48 kHz Opus decode without requiring libopus. */
   int16_t decoded[5760]={0};
   r.sample_rate=48000;
   total_samples=largest_packet=frames=0;
   novasdr_pcm_emit(&r,decoded,G_N_ELEMENTS(decoded));
   assert(total_samples==G_N_ELEMENTS(decoded));
   assert(frames==3 && largest_packet<=RRP_BRIDGE_MEDIA_SAMPLES);
   r.sample_rate=12000;
   packet[sizeof(packet)-1]=0;
   audio_packet(&r,packet,sizeof(packet));
   assert(frames==4); /* Valid data must decode even when trailer is bad;
                         malformed trailer is diagnosed after the frame. */
   puts("PASS: NovaSDR ADPCM, bounded Opus PCM packetization, frame validation and trailer checks");
   return 0;
}
