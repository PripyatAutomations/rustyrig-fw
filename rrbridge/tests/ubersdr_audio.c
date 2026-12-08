// SPDX-License-Identifier: GPL-2.0-only
/* Native UberSDR v4 framing and session registration checks. */
#include "../module.ubersdr.c"
#include <assert.h>
#include <stdio.h>
long long mono_us(void) { return 123456LL; }
static unsigned state_calls, complete_calls, status_calls;
static uint64_t state_hz, completed_request;
static bool completion_ok;
static char state_mode[16];
static void state_callback(void *user,bool online,uint64_t hz,const char *mode) {
   (void)user;
   assert(online);
   state_calls++;state_hz=hz;
   snprintf(state_mode,sizeof(state_mode),"%s",mode);
}
static void complete_callback(void *user,uint64_t request,bool ok) {
   (void)user;
   complete_calls++;completed_request=request;completion_ok=ok;
}
static void status_callback(void *user,const char *message) {
   (void)user;(void)message;
   status_calls++;
}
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
   assert(valid_mode("USB") && valid_mode("cwl") && valid_mode("NFM") &&
          valid_mode("CW") && !valid_mode("IQ"));
   int lo=0,hi=0;
   uber_passband("LSB",&lo,&hi);
   assert(lo==-2700 && hi==-100);
   uber_passband("USB",&lo,&hi);
   assert(lo==100 && hi==2700);
   uber_passband("CWN",&lo,&hi);
   assert(lo==-600 && hi==-100);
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
   /* Tune success belongs to a matching upstream status, not to a PCM frame. */
   r.online=true;r.request=71;r.wanted=7200000;
   snprintf(r.wanted_mode,sizeof(r.wanted_mode),"lsb");
   snprintf(r.mode,sizeof(r.mode),"usb");
   r.frequency=7100000;
   r.host.state=state_callback;r.host.complete=complete_callback;
   r.host.status=status_callback;
   const char unrelated[]="{\"type\":\"status\",\"frequency\":7100000,\"mode\":\"usb\"}";
   ws_event(NULL,RR_TRANSPORT_EVENT_MESSAGE,NULL,(const uint8_t *)unrelated,strlen(unrelated),&r);
   assert(r.request==71 && !complete_calls);
   const char confirmed[]="{\"type\":\"status\",\"frequency\":7200000,\"mode\":\"lsb\"}";
   ws_event(NULL,RR_TRANSPORT_EVENT_MESSAGE,NULL,(const uint8_t *)confirmed,strlen(confirmed),&r);
   assert(r.request==0 && complete_calls==1 && completed_request==71 && completion_ok);
   assert(state_calls==1 && state_hz==7200000 && !strcmp(state_mode,"lsb"));
   /* Upstream control errors reject the command without taking RX offline. */
   r.request=72;r.wanted=7300000;
   const char denied[]="{\"type\":\"error\",\"error\":\"Frequency out of range\"}";
   ws_event(NULL,RR_TRANSPORT_EVENT_MESSAGE,NULL,(const uint8_t *)denied,strlen(denied),&r);
   assert(!r.request && complete_calls==2 && completed_request==72 && !completion_ok);
   assert(r.online && status_calls>=2);
   /* Native waterfall: full 8-bit row, delta, and truncated-frame
    * rejection share the normal bounded RF spectrum IPC. */
   r.waterfall_enabled=true;
   r.bin_bandwidth=2500.0;
   uint8_t spec[22+1024]={0};
   memcpy(spec,"SPEC",4);spec[4]=1;spec[5]=3;
   uint64_t center=7200000;
   for (unsigned i=0;i<8;i++) spec[14+i]=(uint8_t)(center>>(i*8));
   for (unsigned i=0;i<1024;i++) spec[22+i]=(uint8_t)(i/4);
   assert(spectrum_binary8(&r,spec,sizeof(spec)));
   assert(r.waterfall_ready && r.spectrum_bins==1024 && r.waterfall_rows==1);
   assert(r.spectrum_data[4]==1);
   uint8_t delta[22+5]={0};
   memcpy(delta,"SPEC",4);delta[4]=1;delta[5]=4;
   memcpy(delta+14,spec+14,8);
   delta[22]=1;delta[23]=0; /* exactly one change */
   delta[24]=4;delta[25]=0;delta[26]=220;
   assert(spectrum_binary8(&r,delta,sizeof(delta)));
   assert(r.spectrum_data[4]==220);
   assert(!spectrum_binary8(&r,delta,sizeof(delta)-1));
   assert(!spectrum_binary8(&r,spec,22+99));
   r.waterfall_enabled=false;
   assert(!spectrum_binary8(&r,spec,sizeof(spec)));
   r.rate=48000;r.host.audio_pcm16=sink;
   int16_t samples[5760];
   for (size_t i=0;i<G_N_ELEMENTS(samples);i++) samples[i]=(int16_t)i;
   uber_pcm_emit(&r,samples,G_N_ELEMENTS(samples));
   assert(received_n==G_N_ELEMENTS(samples));
   assert(calls==3 && largest==RRP_BRIDGE_MEDIA_SAMPLES);
   for (size_t i=0;i<received_n;i++) assert(received[i]==samples[i]);
   puts("PASS: UberSDR v4 Opus metadata, signed-varint framing, mode/rate guards, bounded 5760-frame host PCM, monotonic watchdog, shared mode passbands, bounded native RF spectrum rows, confirmed retunes and nonfatal tune errors");
   return 0;
}
