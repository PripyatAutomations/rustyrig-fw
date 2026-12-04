// SPDX-License-Identifier: GPL-3.0-or-later
/* DominoEX IFK+ receive-only worker. FD4 = native-rate S16LE mono PCM;
 * FD1 = bounded domino.decode JSON. No FD5 waveform, rig control or PTT.
 * Uses the separately GPL-3+ licensed fldigi DominoEX ASCII varicode
 * protocol table, never linked into GPL-2-only RustyRig components.
 *
 * First implementation: 18 coherent tone bins, differential (+2) steps,
 * 1..3 nibble self-clocking varicode, burst-onset sample alignment,
 * and bounded idle reset. Full AFC/multipath/fldigi off-air validation
 * is future work; this must not claim general HF robustness yet.
 */
#define _POSIX_C_SOURCE 200809L
#include "domino-varicode.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define PI 3.14159265358979323846
#define HISTORY 16384u
#define ACQUIRE 65536u
#define MAX_TEXT 174u
#define MIN_SIGNAL 0.000018
static volatile sig_atomic_t active=1;
static void stop_signal(int signum) { (void)signum;active=0; }

typedef struct {
   unsigned rate,center,variant,quiet,prev_tone;
   bool reverse,locked,have_previous;
   double baud,spacing,step,boundary,quality;
   uint64_t samples_seen,last_char_sample;
   int16_t ring[HISTORY],startup[ACQUIRE];
   unsigned startup_count,startup_target;
   uint8_t nibbles[3];
   unsigned nibble_count;
   char text[MAX_TEXT];
   unsigned text_count;
} domino_t;

static bool parse_unsigned(const char *s,unsigned *out) {
   if(!s||!*s)return false;
   char *end=NULL;errno=0;
   unsigned long v=strtoul(s,&end,10);
   if(errno||end==s||*end||v>1000000)return false;
   *out=(unsigned)v;return true;
}
static bool setup(domino_t *d,int argc,char **argv) {
   if(argc>4)return false;
   const char *p=argc>1?argv[1]:"DOMINOEX11";
   if(strncmp(p,"DOMINOEX",8))return false;
   p+=8;
   if(!strncmp(p,"5",1)) {d->variant=5;p++;}
   else if(!strncmp(p,"11",2)) {d->variant=11;p+=2;}
   else if(!strncmp(p,"16",2)) {d->variant=16;p+=2;}
   else if(!strncmp(p,"22",2)) {d->variant=22;p+=2;}
   else return false;
   if(*p=='R') {d->reverse=true;p++;}
   if(*p)return false;
   d->rate=16000;d->center=1500;
   if(argc>=3 && (!parse_unsigned(argv[2],&d->center) ||
       d->center<500 || d->center>5000))return false;
   if(argc>=4 && (!parse_unsigned(argv[3],&d->rate) ||
       (d->rate!=16000 && d->rate!=44100 && d->rate!=48000)))
      return false;
   switch(d->variant) {
      case 5:  d->baud=11025./2048.;d->spacing=2*d->baud;break;
      case 11: d->baud=11025./1024.;d->spacing=d->baud;break;
      case 16: d->baud=8000./512.;d->spacing=d->baud;break;
      case 22: d->baud=11025./512.;d->spacing=d->baud;break;
      default:return false;
   }
   if(d->center-9*d->spacing<300 ||
      d->center+9*d->spacing>d->rate/2.-300)return false;
   d->step=d->rate/d->baud;
   d->startup_target=(unsigned)ceil(6.*d->step);
   return d->startup_target<ACQUIRE && d->step<HISTORY/2.+1000;
}
static double power_bin(const int16_t *pcm,unsigned len,unsigned rate,
                        double hz) {
   if(len<64 || hz<100 || hz>rate/2.-100)return 0.;
   double coeff=2.*cos(2.*PI*hz/rate);
   double q0=0.,q1=0.;
   for(unsigned i=0;i<len;i++) {
      double next=(double)pcm[i]/32768.+coeff*q0-q1;
      q1=q0;q0=next;
   }
   return fmax(0.,4.*(q0*q0+q1*q1-coeff*q0*q1)/((double)len*len));
}
static void emit(domino_t *d) {
   if(!d->text_count)return;
   char escaped[MAX_TEXT*2+1];unsigned j=0;
   for(unsigned i=0;i<d->text_count;i++) {
      char c=d->text[i];
      if(c=='\r')continue;
      if(c=='\n') {escaped[j++]='\\';escaped[j++]='n';continue;}
      if(c=='"' || c=='\\')escaped[j++]='\\';
      if(c>=32 && c<127)escaped[j++]=c;
   }
   escaped[j]=0;
   char out[520];
   int size=snprintf(out,sizeof(out),
       "{\"type\":\"domino.decode\",\"mode\":\"DOMINOEX%u\","
       "\"center_hz\":%u,\"reverse\":%s,\"locked\":%s,"
       "\"sync_quality\":%.2f,\"text\":\"%s\"}\n",
       d->variant,d->center,d->reverse?"true":"false",
       d->locked?"true":"false",d->quality,escaped);
   if(size>0 && (size_t)size<sizeof(out))
      if(write(STDOUT_FILENO,out,(size_t)size)!=(ssize_t)size) { /* drop */ }
   d->text_count=0;
}
static void char_output(domino_t *d,int ch) {
   if(ch=='\r')return;
   if(ch!='\n' && (ch<32 || ch>126))return;
   if(d->text_count+1>=MAX_TEXT)emit(d);
   d->text[d->text_count++]=(char)ch;
   d->last_char_sample=d->samples_seen;
   if(ch=='\n')emit(d);
}
static void nibble(domino_t *d,unsigned value) {
   if(value>15)return;
   if(!(value&8)) {
      int old=rr_domino_varidec(d->nibbles,d->nibble_count);
      if(old>=0)char_output(d,old);
      d->nibble_count=0;
   }
   if(d->nibble_count<3)d->nibbles[d->nibble_count++]=(uint8_t)value;
   else d->nibble_count=4;
}
static void symbol(domino_t *d,unsigned bin) {
   if(d->have_previous) {
      int delta=rr_domino_step(d->prev_tone,bin);
      if(delta>=0)nibble(d,(unsigned)delta);
      else d->nibble_count=0;
   }
   d->prev_tone=bin;d->have_previous=true;
}
static void receive_locked(domino_t *d,int16_t pcm) {
   d->ring[d->samples_seen&(HISTORY-1u)]=pcm;
   d->samples_seen++;
   if((double)d->samples_seen>=d->boundary) {
      unsigned count=(unsigned)round(d->step);
      if(count>10000 || count<64)return;
      int16_t window[10000];
      for(unsigned j=0;j<count;j++)
         window[j]=d->ring[(d->samples_seen-count+j)&(HISTORY-1u)];
      double peak=0.,second=0.;
      unsigned best=0;
      for(unsigned t=0;t<RR_DOMINO_TONES;t++) {
         double freq=d->center+((double)t-8.5)*d->spacing;
         double score=power_bin(window,count,d->rate,freq);
         if(score>peak){second=peak;peak=score;best=t;}
         else if(score>second)second=score;
      }
      d->quality=peak/(second+1e-8);
      if(peak>MIN_SIGNAL && d->quality>1.12) {
         symbol(d,d->reverse?17u-best:best);
         d->quiet=0;
      } else if(++d->quiet>9) {
         emit(d);
         d->locked=false;
         d->startup_count=0;
         d->samples_seen=0;
         d->have_previous=false;
         d->nibble_count=0;
         d->quiet=0;
         return;
      }
      d->boundary+=d->step;
   }
   if(d->text_count && d->samples_seen-d->last_char_sample>d->rate*2u)
      emit(d);
}
static bool detect_start(domino_t *d,unsigned *onset) {
   unsigned quarter=(unsigned)(d->step/8.);
   if(quarter<8)return false;
   double highest=0.;
   unsigned n=d->startup_count;
   for(unsigned j=0;j+quarter<=n;j+=quarter) {
      double sum=0.;
      for(unsigned k=j;k<j+quarter;k++)
         sum+=(double)d->startup[k]*d->startup[k];
      double rms=sqrt(sum/quarter);
      if(rms>highest)highest=rms;
   }
   if(highest<600.)return false;
   for(unsigned j=0;j+quarter<=n;j+=quarter) {
      double sum=0.;
      for(unsigned k=j;k<j+quarter;k++)
         sum+=(double)d->startup[k]*d->startup[k];
      if(sqrt(sum/quarter)>fmax(600.,highest*.25)) {
         *onset=j;
         return true;
      }
   }
   return false;
}
static void receive(domino_t *d,int16_t pcm) {
   if(d->locked){receive_locked(d,pcm);return;}
   if(d->startup_count>=ACQUIRE)return;
   d->startup[d->startup_count++]=pcm;
   if(d->startup_count<d->startup_target)return;
   unsigned onset=0;
   if(detect_start(d,&onset)) {
      d->locked=true;
      d->samples_seen=0;
      d->boundary=onset+d->step;
      d->have_previous=false;
      d->nibble_count=0;
      unsigned stored=d->startup_count;
      for(unsigned i=0;i<stored;i++)
         receive_locked(d,d->startup[i]);
      d->startup_count=0;
   } else {
      unsigned keep=(unsigned)d->step;
      memmove(d->startup,d->startup+d->startup_count-keep,
              keep*sizeof(d->startup[0]));
      d->startup_count=keep;
   }
}
int main(int argc,char **argv) {
   domino_t *d=calloc(1,sizeof(*d));
   if(!d)return 1;
   if(!setup(d,argc,argv)) {
      fprintf(stderr,"Usage: rrmodem-domino [DOMINOEX5|DOMINOEX11|DOMINOEX16|DOMINOEX22][R] [center=1500] [16000|44100|48000] (RX only)\n");
      free(d);return 2;
   }
   signal(SIGTERM,stop_signal);
   signal(SIGINT,stop_signal);
   signal(SIGPIPE,SIG_IGN);
   int flags=fcntl(STDOUT_FILENO,F_GETFL);
   if(flags>=0)(void)fcntl(STDOUT_FILENO,F_SETFL,flags|O_NONBLOCK);
   unsigned char buffer[4096],low=0;bool odd=false;
   while(active) {
      struct pollfd pfd={4,POLLIN,0};
      int rc=poll(&pfd,1,100);
      if(rc<0){if(errno==EINTR)continue;break;}
      if(!rc)continue;
      if(pfd.revents&POLLIN) {
         ssize_t n=read(4,buffer,sizeof(buffer));
         if(n<0&&(errno==EINTR||errno==EAGAIN))continue;
         if(n<=0)break;
         for(ssize_t j=0;j<n;j++) {
            if(!odd){low=buffer[j];odd=true;continue;}
            int16_t sample=(int16_t)((uint16_t)low|((uint16_t)buffer[j]<<8));
            odd=false;receive(d,sample);
         }
      }
      if((pfd.revents&(POLLHUP|POLLERR|POLLNVAL))&&!(pfd.revents&POLLIN))break;
   }
   emit(d);free(d);return 0;
}
