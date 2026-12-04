// SPDX-License-Identifier: GPL-3.0-or-later
/* Receive-only THROB/THROBX 2-tone symbol decoder.
 * Protocol mapping adapted from fldigi src/throb/throb.cxx, GPL-3.0+,
 * by Dave Freese (W1HKJ) and other fldigi contributors.
 * This standalone GPL-3+ executable is not linked into GPL-2-only code.
 *
 * FD4: mono S16LE 16/44.1/48 kHz; FD1: bounded throb.decode JSON.
 * No FD5 waveform, radio access, PTT or TX permissions.
 * Burst-aligned experimental RX: fixed symbol timing, no AFC yet.
 */
#define _POSIX_C_SOURCE 200809L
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
#define RING_LEN 65536u
#define BUFFER_LEN 160000u
#define TEXT_LEN 176u
typedef struct {uint8_t lo,hi;} pair_t;
static const pair_t throb_pairs[45]={{4,4},{3,4},{0,1},{0,2},{0,3},{3,5},{0,4},{0,5},{0,6},{2,6},{0,7},{1,2},{1,3},{1,7},{1,4},{4,5},{1,5},{1,8},{2,3},{2,4},{0,8},{2,5},{7,8},{2,7},{2,2},{1,1},{0,0},{2,8},{3,6},{3,7},{3,8},{4,6},{4,7},{4,8},{5,6},{5,7},{5,8},{6,7},{6,8},{7,7},{6,6},{5,5},{3,3},{8,8},{1,6}};
static const pair_t throbx_pairs[55]={{5,10},{0,5},{1,5},{1,4},{1,6},{1,7},{4,5},{1,8},{1,9},{3,7},{3,5},{1,10},{2,3},{2,4},{2,5},{5,8},{5,9},{2,6},{2,7},{2,8},{5,7},{5,6},{2,9},{2,10},{3,4},{3,6},{3,8},{3,9},{0,1},{0,2},{0,3},{0,4},{0,6},{0,7},{0,8},{0,9},{1,2},{1,3},{3,10},{4,6},{4,7},{4,8},{4,9},{4,10},{6,7},{6,8},{6,9},{6,10},{7,8},{7,9},{7,10},{8,9},{8,10},{9,10},{0,10}};
static const char throb_chars[45]={
   0,'A','B','C','D',0,'F','G','H','I','J','K','L','M','N','O',
   'P','Q','R','S','T','U','V','W','X','Y','Z',
   '1','2','3','4','5','6','7','8','9','0',',','.',39,'/',')','(','E',' '
};
static const char throbx_chars[55]={
   0,' ','A','B','C','D','E','F','G','H','I','J','K','L','M',
   'N','O','P','Q','R','S','T','U','V','W','X','Y','Z',
   '1','2','3','4','5','6','7','8','9','0',',','.',39,'/',')','(',
   '#','"','+','-',';',':','?','!','@','=','\n'
};
static volatile sig_atomic_t running=1;
static void stop(int signum){(void)signum;running=0;}
typedef struct {
   unsigned rate,center,baud,tones,variant;
   bool extended,reverse,locked,shift;
   double spacing,step,boundary;
   uint64_t samples,last_char;
   unsigned buffered,buffer_target,quiet;
   int16_t ring[RING_LEN],startup[BUFFER_LEN];
   char last_decoded;
   char text[TEXT_LEN];unsigned used;
} throb_t;
static bool number(const char *str,unsigned min,unsigned max,unsigned *value) {
   if(!str||!*str)return false;
   errno=0;char *end=NULL;unsigned long n=strtoul(str,&end,10);
   if(errno||end==str||*end||n<min||n>max)return false;
   *value=(unsigned)n;return true;
}
static bool setup(throb_t *t,int argc,char **argv) {
   if(argc>4)return false;
   const char *p=argc>1?argv[1]:"THROB2";
   if(!strncmp(p,"THROBX",6)){t->extended=true;p+=6;}
   else if(!strncmp(p,"THROB",5))p+=5;
   else return false;
   if(p[0]!='1'&&p[0]!='2'&&p[0]!='4')return false;
   t->baud=(unsigned)(p[0]-'0');p++;
   if(*p=='R'){t->reverse=true;p++;}
   if(*p)return false;
   t->tones=t->extended?11:9;
   t->spacing=t->extended?(t->baud==4?15.625:7.8125):
                                 (t->baud==4?16.:8.);
   t->rate=16000;t->center=1500;
   if(argc>=3&&!number(argv[2],350,5000,&t->center))return false;
   if(argc>=4&&!number(argv[3],16000,48000,&t->rate))return false;
   if(t->rate!=16000&&t->rate!=44100&&t->rate!=48000)return false;
   if(t->center<0.5*(t->tones-1)*t->spacing+200. ||
      t->center+0.5*(t->tones-1)*t->spacing+200.>=t->rate/2)return false;
   t->step=(double)t->rate/t->baud;
   t->buffer_target=(unsigned)(t->step*2.5);
   if(t->buffer_target>=BUFFER_LEN||t->step>=RING_LEN)return false;
   return true;
}
static void publish(throb_t *t) {
   if(!t->used)return;
   char escaped[TEXT_LEN*2+4];unsigned n=0;
   for(unsigned i=0;i<t->used;i++) {
      char ch=t->text[i];
      if(ch=='\n'){escaped[n++]='\\';escaped[n++]='n';continue;}
      if(ch=='"'||ch=='\\')escaped[n++]='\\';
      if(ch>=32&&ch<=126)escaped[n++]=ch;
   }
   escaped[n]=0;
   char line[520];
   int len=snprintf(line,sizeof(line),
      "{\"type\":\"throb.decode\",\"mode\":\"THROB%s%u\","
      "\"center_hz\":%u,\"reverse\":%s,\"locked\":true,\"text\":\"%s\"}\n",
      t->extended?"X":"",t->baud,t->center,
      t->reverse?"true":"false",escaped);
   if(len>0&&(size_t)len<sizeof(line))
      if(write(STDOUT_FILENO,line,(size_t)len)!=(ssize_t)len){/* drop */}
   t->used=0;
}
static void output_char(throb_t *t,char ch) {
   if(ch!='\n'&&(ch<32||ch>=127))return;
   if(t->used+1>=TEXT_LEN)publish(t);
   t->text[t->used++]=ch;t->last_char=t->samples;
   if(ch=='\n')publish(t);
}
static void decode_pair(throb_t *t,unsigned lo,unsigned hi) {
   const pair_t *pairs=t->extended?throbx_pairs:throb_pairs;
   unsigned count=t->extended?55:45;
   if(!t->extended&&t->shift) {
      if(lo==0&&hi==8)output_char(t,'?');
      if(lo==1&&hi==7)output_char(t,'@');
      if(lo==2&&hi==6)output_char(t,'=');
      if(lo==4&&hi==4)output_char(t,'\n');
      t->shift=false;return;
   }
   if(!t->extended&&lo==3&&hi==5){t->shift=true;return;}
   for(unsigned i=0;i<count;i++) {
      if(pairs[i].lo!=lo||pairs[i].hi!=hi)continue;
      if(!t->extended&&i==0)return; /* idle */
      if(t->extended&&(i==0||i==1)) {
         if(t->last_decoded&&t->last_decoded!=' '){
            output_char(t,' ');t->last_decoded=' ';
         }else t->last_decoded=0;
         return;
      }
      char ch=t->extended?throbx_chars[i]:throb_chars[i];
      if(ch) {output_char(t,ch);t->last_decoded=ch;}
      return;
   }
}
static double bin_power(const int16_t *pcm,unsigned count,unsigned rate,
                        double frequency) {
   double c=2.*cos(2.*PI*frequency/rate),a=0.,b=0.;
   for(unsigned i=0;i<count;i++) {
      /* No forced phase relationship between two concurrent tones. */
      double x=(double)pcm[i]/32768.+c*a-b;
      b=a;a=x;
   }
   return fmax(0.,4.*(a*a+b*b-c*a*b)/((double)count*count));
}
static void locked_sample(throb_t *t,int16_t pcm) {
   t->ring[t->samples&(RING_LEN-1u)]=pcm;
   t->samples++;
   if((double)t->samples>=t->boundary) {
      unsigned n=(unsigned)t->step;
      if(n<64||n>=RING_LEN)return;
      /* Extract exactly one symbol without an unbounded accumulation. */
      int16_t word[48000];
      if(n>sizeof(word)/sizeof(word[0]))return;
      for(unsigned j=0;j<n;j++)
         word[j]=t->ring[(t->samples-n+j)&(RING_LEN-1u)];
      double strongest=0.,second=0.,total=0.;
      unsigned first=0,other=0;
      double power[11]={0};
      for(unsigned k=0;k<t->tones;k++) {
         double freq=t->center+((double)k-0.5*(t->tones-1))*t->spacing;
         power[k]=bin_power(word,n,t->rate,freq);
         total+=power[k];
         if(power[k]>strongest){second=strongest;other=first;strongest=power[k];first=k;}
         else if(power[k]>second){second=power[k];other=k;}
      }
      if(strongest>0.00002&&strongest>total/t->tones*2.0) {
         if(!t->extended&&strongest>second*2.2)other=first;
         if(t->reverse){first=t->tones-1-first;other=t->tones-1-other;}
         if(first>other){unsigned swap=first;first=other;other=swap;}
         decode_pair(t,first,other);
         t->quiet=0;
      }else if(++t->quiet>=6) {
         publish(t);t->quiet=0;
      }
      t->boundary+=t->step;
   }
   if(t->used&&t->samples-t->last_char>t->rate*3u)publish(t);
}
static bool find_onset(throb_t *t,unsigned *out) {
   unsigned count=t->buffered;
   unsigned chunk=(unsigned)(t->rate*0.015);
   double peak=0.;
   for(unsigned j=0;j+chunk<=count;j+=chunk) {
      double energy=0.;
      for(unsigned k=j;k<j+chunk;k++){
         double v=t->startup[k];energy+=v*v;
      }
      peak=fmax(peak,sqrt(energy/chunk));
   }
   if(peak<550.)return false;
   for(unsigned j=0;j+chunk<=count;j+=chunk) {
      double energy=0.;
      for(unsigned k=j;k<j+chunk;k++){
         double v=t->startup[k];energy+=v*v;
      }
      if(sqrt(energy/chunk)>fmax(550.,peak*0.25)){
         *out=j;return true;
      }
   }
   return false;
}
static void input_sample(throb_t *t,int16_t pcm) {
   if(t->locked){locked_sample(t,pcm);return;}
   t->startup[t->buffered++]=pcm;
   if(t->buffered<t->buffer_target)return;
   unsigned onset=0;
   if(find_onset(t,&onset)) {
      t->locked=true;t->samples=0;t->boundary=onset+t->step;
      unsigned buffered=t->buffered;
      for(unsigned i=0;i<buffered;i++)locked_sample(t,t->startup[i]);
      t->buffered=0;
   }else {
      unsigned keep=(unsigned)t->step;
      memmove(t->startup,t->startup+t->buffered-keep,
              keep*sizeof(t->startup[0]));
      t->buffered=keep;
   }
}
int main(int argc,char **argv) {
   throb_t *t=calloc(1,sizeof(*t));
   if(!t)return 1;
   if(!setup(t,argc,argv)) {
      fprintf(stderr,"Usage: rrmodem-throb [THROB1|2|4|THROBX1|2|4][R] [center=1500] [16000|44100|48000] (RX only)\n");
      free(t);return 2;
   }
   signal(SIGINT,stop);signal(SIGTERM,stop);signal(SIGPIPE,SIG_IGN);
   int flags=fcntl(STDOUT_FILENO,F_GETFL);
   if(flags>=0)(void)fcntl(STDOUT_FILENO,F_SETFL,flags|O_NONBLOCK);
   unsigned char input[4096],low=0;bool odd=false;
   while(running) {
      struct pollfd pfd={.fd=4,.events=POLLIN};
      int rc=poll(&pfd,1,100);
      if(rc<0){if(errno==EINTR)continue;break;}
      if(!rc)continue;
      if(pfd.revents&POLLIN) {
         ssize_t n=read(4,input,sizeof(input));
         if(n<0&&(errno==EINTR||errno==EAGAIN))continue;
         if(n<=0)break;
         for(ssize_t i=0;i<n;i++) {
            if(!odd){low=input[i];odd=true;continue;}
            int16_t v=(int16_t)((uint16_t)low|((uint16_t)input[i]<<8));
            odd=false;input_sample(t,v);
         }
      }
      if((pfd.revents&(POLLHUP|POLLERR|POLLNVAL))&&!(pfd.revents&POLLIN))break;
   }
   publish(t);free(t);return 0;
}
