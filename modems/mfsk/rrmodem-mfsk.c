// SPDX-License-Identifier: GPL-2.0-only
/* Native MFSK16 text RX (experimental, correctly tuned/phase-aligned).
 * FD4: 16/44.1/48k mono S16LE; FD1: bounded mfsk.decode JSON.
 * 16 coherent Goertzel channels, Gray decode, 4x4x10 deinterleaver,
 * NASA K7 rate-1/2 Viterbi (hard decisions), MFSK Varicode.
 * RX only: does not open an audio device, FD5, rig control or PTT.
 *
 * This first version needs accurate center frequency and symbol alignment
 * (e.g. recording.playback generated fixture). Live-RF AFC/clock recovery,
 * soft Viterbi and long-term drift tracking remain separate work.
 */
#define _POSIX_C_SOURCE 200809L
#include "mfsk16-protocol.h"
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
#define TRACE_BITS 48u
#define MAX_TEXT 176u
#define PUNCTURE 2u
#define UNREACHABLE 1000000

static volatile sig_atomic_t active=1;
static void stop_signal(int sig) {(void)sig;active=0;}

typedef struct {
   uint8_t cells[RR_MFSK16_INTERLEAVE_DEPTH][4][4];
} deinterleaver_t;
typedef struct {
   int score[64];
   uint64_t paths[64];
   unsigned steps;
} viterbi_t;
typedef struct {
   unsigned sample_rate,center;
   bool reverse;
   double coeff[16], s1[16],s2[16];
   uint64_t sample_number;
   double boundary,step_samples;
   deinterleaver_t interleave;
   viterbi_t fec;
   uint8_t pair[2];
   unsigned pair_used;
   uint32_t datashreg;
   char text[MAX_TEXT];
   size_t text_used;
   uint64_t last_output_sample;
} mfsk_t;

static bool number(const char *s,unsigned *result) {
   if(!s || !*s)return false;
   char *end=NULL;errno=0;
   unsigned long v=strtoul(s,&end,10);
   if(errno || end==s || *end || v>1000000)return false;
   *result=(unsigned)v;
   return true;
}
static bool setup(mfsk_t *m,int argc,char **argv) {
   if(argc<1 || argc>4)return false;
   const char *mode=argc>=2?argv[1]:"MFSK16";
   if(!strcmp(mode,"MFSK16"))m->reverse=false;
   else if(!strcmp(mode,"MFSK16R"))m->reverse=true;
   else return false;
   m->center=RR_MFSK16_CENTER_HZ;
   m->sample_rate=16000;
   if(argc>=3 && (!number(argv[2],&m->center) || m->center<350 ||
                   m->center>5000))return false;
   if(argc==4 && (!number(argv[3],&m->sample_rate) ||
      (m->sample_rate!=16000 && m->sample_rate!=44100 &&
       m->sample_rate!=48000)))return false;
   if(m->center<300 || m->center+300>=m->sample_rate/2)return false;
   m->step_samples=m->sample_rate/RR_MFSK16_BAUD;
   m->boundary=m->step_samples;
   for(unsigned k=0;k<16;k++) {
      double hz=m->center+((double)k-7.5)*RR_MFSK16_SPACING;
      m->coeff[k]=2.*cos(2.*PI*hz/m->sample_rate);
   }
   for(unsigned k=0;k<RR_MFSK16_INTERLEAVE_DEPTH;k++)
      for(unsigned i=0;i<4;i++)
         for(unsigned j=0;j<4;j++)
            m->interleave.cells[k][i][j]=PUNCTURE;
   for(unsigned state=0;state<64;state++)
      m->fec.score[state]=state?UNREACHABLE:0;
   m->datashreg=1;
   return true;
}
static void flush_text(mfsk_t *m) {
   if(!m->text_used)return;
   char escaped[MAX_TEXT*2+1];
   unsigned p=0;
   for(size_t i=0;i<m->text_used;i++) {
      unsigned char ch=(unsigned char)m->text[i];
      if(ch=='"' || ch=='\\')escaped[p++]='\\';
      if(ch>=32 && ch<127)escaped[p++]=(char)ch;
   }
   escaped[p]=0;
   char line[512];
   int n=snprintf(line,sizeof(line),
      "{\"type\":\"mfsk.decode\",\"mode\":\"MFSK16\","
      "\"center_hz\":%u,\"reverse\":%s,\"text\":\"%s\"}\n",
      m->center,m->reverse?"true":"false",escaped);
   if(n>0 && (size_t)n<sizeof(line)) {
      ssize_t written=write(STDOUT_FILENO,line,(size_t)n);
      if(written<0) { /* nonblocking FD1 may drop one record */ }
   }
   m->text_used=0;
}
static void text_char(mfsk_t *m,int ch) {
   if(ch=='\n' || ch=='\r') {flush_text(m);return;}
   if(ch<32 || ch>=127)return;
   if(m->text_used+1>=MAX_TEXT)flush_text(m);
   m->text[m->text_used++]=(char)ch;
   m->last_output_sample=m->sample_number;
}
/* Varicode codewords include two trailing zeros. The NEXT leading one
 * completes the delimiter 001 and consumes the existing codeword. */
static void recovered_bit(mfsk_t *m,unsigned bit) {
   m->datashreg=((m->datashreg<<1)|(bit&1u))&0x1ffffu;
   if((m->datashreg&7u)==1u) {
      unsigned code=m->datashreg>>1;
      text_char(m,rr_mfsk_varidec(code));
      m->datashreg=1;
   }
}
/* Viterbi hard-decision survivor history. 64 states for K=7, with
 * 48-bit traceback. Best-state old bit is emitted once per coded pair.
 * Metrics are renormalized every step to avoid overflow. */
static void fec_pair(mfsk_t *m,unsigned b0,unsigned b1) {
   viterbi_t *v=&m->fec;
   int next[64];
   uint64_t paths[64];
   for(unsigned i=0;i<64;i++) {next[i]=UNREACHABLE;paths[i]=0;}
   for(unsigned prev=0;prev<64;prev++) {
      if(v->score[prev]>=UNREACHABLE)continue;
      for(unsigned bit=0;bit<2;bit++) {
         unsigned reg=((prev<<1)|bit)&127u;
         unsigned state=reg&63u;
         unsigned e0=rr_mfsk_parity(reg&RR_MFSK16_POLY1);
         unsigned e1=rr_mfsk_parity(reg&RR_MFSK16_POLY2);
         int score=v->score[prev]+(e0!=b0)+(e1!=b1);
         if(score<next[state]) {
            next[state]=score;
            paths[state]=(v->paths[prev]<<1)|bit;
         }
      }
   }
   int minimum=UNREACHABLE;
   unsigned best=0;
   for(unsigned st=0;st<64;st++) {
      if(next[st]<minimum) {minimum=next[st];best=st;}
   }
   for(unsigned st=0;st<64;st++) {
      v->score[st]=next[st]>=UNREACHABLE?UNREACHABLE:next[st]-minimum;
      v->paths[st]=paths[st];
   }
   v->steps++;
   if(v->steps>=TRACE_BITS)
      recovered_bit(m,(unsigned)((v->paths[best]>>(TRACE_BITS-1u))&1u));
}
/* Reverse 4x4x10 diagonal interleaver; 2 means a startup puncture.
 * The bit ordering is MSB first for each Gray-decoded four-bit symbol. */
static void symbol_bits(mfsk_t *m,unsigned gray_tone) {
   unsigned binary=rr_mfsk_gray_decode(gray_tone);
   uint8_t bits[4];
   for(unsigned i=0;i<4;i++)
      bits[i]=(uint8_t)((binary>>(3u-i))&1u);
   for(unsigned k=0;k<RR_MFSK16_INTERLEAVE_DEPTH;k++) {
      for(unsigned i=0;i<4;i++) {
         uint8_t *line=m->interleave.cells[k][i];
         for(unsigned j=0;j<3;j++)line[j]=line[j+1];
         line[3]=bits[i];
      }
      for(unsigned i=0;i<4;i++)
         bits[i]=m->interleave.cells[k][i][i];
   }
   for(unsigned i=0;i<4;i++) {
      m->pair[m->pair_used++]=bits[i];
      if(m->pair_used==2) {
         if(m->pair[0]<2 && m->pair[1]<2)
            fec_pair(m,m->pair[0],m->pair[1]);
         m->pair_used=0;
      }
   }
}
static void finish_symbol(mfsk_t *m) {
   double powers[16];
   double strongest=0,second=0;
   unsigned winning=0;
   for(unsigned i=0;i<16;i++) {
      double first=m->s1[i],prior=m->s2[i];
      double power=first*first+prior*prior-m->coeff[i]*first*prior;
      powers[i]=fmax(0,power);
      m->s1[i]=m->s2[i]=0;
      if(powers[i]>strongest) {
         second=strongest;strongest=powers[i];winning=i;
      } else if(powers[i]>second)second=powers[i];
   }
   /* Drop silent and extremely ambiguous symbols; do not fabricate text
    * from a disconnected audio source. */
   if(strongest<15. || strongest<second*1.15)return;
   symbol_bits(m,m->reverse?(15u-winning):winning);
}
static void sample(mfsk_t *m,int16_t pcm) {
   double x=(double)pcm/32768.;
   for(unsigned i=0;i<16;i++) {
      double y=x+m->coeff[i]*m->s1[i]-m->s2[i];
      m->s2[i]=m->s1[i];m->s1[i]=y;
   }
   m->sample_number++;
   if((double)m->sample_number>=m->boundary) {
      finish_symbol(m);
      m->boundary+=m->step_samples;
   }
   if(m->text_used &&
      m->sample_number-m->last_output_sample>m->sample_rate*1.0)
      flush_text(m);
}
int main(int argc,char **argv) {
   mfsk_t m={0};
   if(!setup(&m,argc,argv)) {
      fprintf(stderr,"Usage: rrmodem-mfsk [MFSK16|MFSK16R] [center_hz=1500] [16000|44100|48000] (RX only)\n");
      return 2;
   }
   signal(SIGTERM,stop_signal);
   signal(SIGINT,stop_signal);
   signal(SIGPIPE,SIG_IGN);
   int flags=fcntl(STDOUT_FILENO,F_GETFL);
   if(flags>=0)(void)fcntl(STDOUT_FILENO,F_SETFL,flags|O_NONBLOCK);
   uint8_t buf[4096],low=0;
   bool odd=false;
   while(active) {
      struct pollfd p={.fd=4,.events=POLLIN};
      int result=poll(&p,1,100);
      if(result<0) {if(errno==EINTR)continue;break;}
      if(!result)continue;
      if(p.revents&POLLIN) {
         ssize_t count=read(4,buf,sizeof(buf));
         if(count<0 && (errno==EINTR || errno==EAGAIN))continue;
         if(count<=0)break;
         for(ssize_t i=0;i<count;i++) {
            if(!odd){low=buf[i];odd=true;continue;}
            int16_t pcm=(int16_t)((uint16_t)low|((uint16_t)buf[i]<<8));
            odd=false;
            sample(&m,pcm);
         }
      }
      if((p.revents&(POLLERR|POLLHUP|POLLNVAL)) && !(p.revents&POLLIN))break;
   }
   flush_text(&m);
   return 0;
}
