// SPDX-License-Identifier: GPL-3.0-or-later
/* Offline synthetic Contestia transmitter for receive tests ONLY.
 * Uses the already-installed Jalocha protocol engine directly; no
 * audio device, PTT, CAT or worker FD5 is ever accessible.
 * Emits 16-kHz S16LE after deterministic 2:1 upsampling.
 */
#include <jalocha/pj_mfsk.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <cstdint>

static void output_pcm(double value) {
   if(!std::isfinite(value))value=0.;
   value=std::clamp(value,-1.,1.)*.72;
   int16_t sample=static_cast<int16_t>(std::lrint(value*32767.));
   unsigned char bytes[4]={
      static_cast<unsigned char>(sample&255),
      static_cast<unsigned char>((static_cast<uint16_t>(sample)>>8)&255),
      static_cast<unsigned char>(sample&255),
      static_cast<unsigned char>((static_cast<uint16_t>(sample)>>8)&255)
   };
   if(fwrite(bytes,1,sizeof(bytes),stdout)!=sizeof(bytes))exit(1);
}
int main(int argc,char **argv) {
   if(argc!=3)return 2;
   unsigned tones=static_cast<unsigned>(atoi(argv[1]));
   unsigned bandwidth=static_cast<unsigned>(atoi(argv[2]));
   if((tones!=8 && tones!=16 && tones!=32) ||
      (bandwidth!=250 && bandwidth!=500 && bandwidth!=1000))return 2;
   MFSK_Transmitter<double> tx;
   tx.bContestia=true;
   tx.Tones=tones;tx.Bandwidth=bandwidth;
   tx.SampleRate=8000;
   tx.OutputSampleRate=8000;
   tx.Reverse=0;
   tx.FirstCarrierMultiplier=static_cast<float>(
      (1500.-bandwidth*(1.-.5/tones)/2.)/500.);
   if(tx.Preset()<0)return 1;
   MFSK_Receiver<double> check;
   check.bContestia=true;
   check.Tones=tones;
   check.Bandwidth=bandwidth;
   check.SampleRate=8000;
   check.InputSampleRate=8000;
   check.SyncMargin=8;check.SyncIntegLen=4;check.SyncThreshold=3.;
   check.Reverse=0;
   check.FirstCarrierMultiplier=tx.FirstCarrierMultiplier;
   if(check.Preset()<0)return 1;
   size_t direct_chars=0;
   srand(42);
   tx.Start();
   const char *text="CQ CQ TEST 599 DE TEST\r\n";
   tx.PutChar(0);
   for(unsigned j=0;j<5;j++)
      for(const char *p=text;*p;p++)tx.PutChar(static_cast<uint8_t>(*p));
   tx.Stop();
   std::vector<double> audio(tx.MaxOutputLen);
   unsigned loops=0;
   while(tx.Running() && ++loops<200000) {
      int count=tx.Output(audio.data());
      if(count<0)return 1;
      if(count>0) {
         if(check.Process(audio.data(),static_cast<size_t>(count))<0)return 1;
         uint8_t decoded=0;
         while(check.GetChar(decoded)>0)direct_chars++;
      }
      for(int i=0;i<count;i++)output_pcm(audio[i]);
   }
   if(tx.Running())return 1;
   check.Flush();
   uint8_t decoded=0;
   while(check.GetChar(decoded)>0)direct_chars++;
   fprintf(stderr,"Contestia direct-8000Hz-check chars=%zu SNR=%.3f offset=%.3f\n",
           direct_chars,check.SignalToNoiseRatio(),check.FrequencyOffset());
   for(unsigned j=0;j<16000;j++)output_pcm(0.);
   return 0;
}
