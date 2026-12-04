// SPDX-License-Identifier: GPL-3.0-or-later
/* Contestia RX-only worker via the already packaged Jalocha DSP dependency.
 * Same lib/license boundary as rrmodem-olivia, but NO fd5, TX command or PTT.
 * FD4 is 16 kHz S16LE mono; stdout is bounded JSON per text line.
 */
#define _POSIX_C_SOURCE 200809L
#include <jalocha/pj_mfsk.h>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>
#include <string>

static volatile sig_atomic_t running=1;
static void stop_signal(int) {running=0;}

static bool parse(const char *s,unsigned *out) {
   if(!s || !*s)return false;
   char *end=nullptr;errno=0;
   unsigned long v=strtoul(s,&end,10);
   if(errno || !end || *end || v>1000000)return false;
   *out=static_cast<unsigned>(v);
   return true;
}
static void emit(const std::string &text,unsigned tones,unsigned bandwidth,
                 double snr,double delta) {
   if(text.empty())return;
   std::string sanitized;
   sanitized.reserve(text.size()*2);
   for(unsigned char c:text) {
      if(c=='"' || c=='\\')sanitized.push_back('\\');
      if(c>=32 && c<=126)sanitized.push_back(static_cast<char>(c));
   }
   if(sanitized.empty())return;
   char header[180];
   int count=snprintf(header,sizeof(header),
      "{\"type\":\"contestia.decode\",\"mode\":\"%u/%u\","
      "\"tones\":%u,\"bandwidth_hz\":%u,\"snr\":%.3f,"
      "\"frequency_offset_hz\":%.2f,\"text\":\"",
      tones,bandwidth,tones,bandwidth,std::isfinite(snr)?snr:0.,
      std::isfinite(delta)?delta:0.);
   if(count<0 || static_cast<size_t>(count)>=sizeof(header))return;
   std::string row(header);
   row+=sanitized;
   row+="\"}\n";
   if(row.size()>512)return;
   ssize_t wrote=write(STDOUT_FILENO,row.data(),row.size());
   (void)wrote;
}
int main(int argc,char **argv) {
   unsigned tones=8,bandwidth=250;
   if(argc>3 || (argc>1&&!parse(argv[1],&tones)) ||
      (argc>2&&!parse(argv[2],&bandwidth)) ||
      (tones!=4 && tones!=8 && tones!=16 && tones!=32 && tones!=64) ||
      (bandwidth!=125 && bandwidth!=250 && bandwidth!=500 &&
       bandwidth!=1000 && bandwidth!=2000)) {
      fprintf(stderr,"Usage: rrmodem-contestia [tones=8] [bandwidth=250] (RX only)\n");
      return 2;
   }
   MFSK_Receiver<double> receiver;
   receiver.Tones=tones;
   receiver.Bandwidth=bandwidth;
   receiver.SampleRate=8000;
   receiver.InputSampleRate=8000;
   receiver.SyncMargin=8;
   receiver.SyncIntegLen=4;
   receiver.SyncThreshold=3.;
   receiver.bContestia=true;
   receiver.Reverse=0;
   const double first=(1500.-bandwidth*(1.-.5/tones)/2.)/500.;
   receiver.FirstCarrierMultiplier=static_cast<float>(first);
   if(receiver.Preset()<0) {
      fprintf(stderr,"Contestia: failed to create FEC receiver\n");
      return 1;
   }
   signal(SIGTERM,stop_signal);
   signal(SIGINT,stop_signal);
   signal(SIGPIPE,SIG_IGN);
   int flags=fcntl(STDOUT_FILENO,F_GETFL);
   if(flags>=0)(void)fcntl(STDOUT_FILENO,F_SETFL,flags|O_NONBLOCK);
   unsigned char incoming[4096],pending=0;
   bool odd=false,paired=false;
   int16_t previous=0;
   double samples[2048];
   std::string line;
   size_t samples_seen=0,chars_seen=0;
   while(running) {
      pollfd pfd={4,POLLIN,0};
      int rc=poll(&pfd,1,100);
      if(rc<0){if(errno==EINTR)continue;break;}
      if(!rc)continue;
      if(pfd.revents&POLLIN) {
         ssize_t n=read(4,incoming,sizeof(incoming));
         if(n<0 && (errno==EINTR || errno==EAGAIN))continue;
         if(n<=0)break;
         unsigned used=0;
         for(ssize_t i=0;i<n;i++) {
            if(!odd){pending=incoming[i];odd=true;continue;}
            int16_t v=static_cast<int16_t>(static_cast<uint16_t>(pending) |
                static_cast<uint16_t>(incoming[i])<<8);
            odd=false;
            samples_seen++;
            if(!paired) {
               previous=v;paired=true;
               continue;
            }
            paired=false;
            /* Match the existing Olivia 16k -> 8k two-frame mixer.
             * The Jalocha reference DSP expects its input clock at 8k.
             * Do not apply its RateConverter twice at 16k. */
            samples[used++]=(static_cast<double>(previous)+v)/65536.;
            if(used==2048) {
               if(receiver.Process(samples,used)<0)return 1;
               used=0;
            }
         }
         if(used && receiver.Process(samples,used)<0)return 1;
         uint8_t ch=0;
         while(receiver.GetChar(ch)>0) {
            chars_seen++;
            if(ch==10 || ch==13) {
               emit(line,tones,bandwidth,receiver.SignalToNoiseRatio(),
                    receiver.FrequencyOffset());
               line.clear();
            } else if(ch>=32 && ch<127) {
               if(line.size()>=120) {
                  emit(line,tones,bandwidth,receiver.SignalToNoiseRatio(),
                       receiver.FrequencyOffset());
                  line.clear();
               }
               line.push_back(static_cast<char>(ch));
            }
         }
      }
      if((pfd.revents&(POLLERR|POLLHUP|POLLNVAL))&&!(pfd.revents&POLLIN))break;
   }
   receiver.Flush();
   uint8_t ch=0;
   while(receiver.GetChar(ch)>0)
      if(ch>=32 && ch<127 && line.size()<120)
         line.push_back(static_cast<char>(ch));
   emit(line,tones,bandwidth,receiver.SignalToNoiseRatio(),
        receiver.FrequencyOffset());
   if(getenv("RR_CONTESTIA_DIAG"))
      fprintf(stderr,"Contestia decoded samples=%zu chars=%zu SNR=%.3f offset=%.3f\n",
         samples_seen,chars_seen,receiver.SignalToNoiseRatio(),
         receiver.FrequencyOffset());
   return 0;
}
