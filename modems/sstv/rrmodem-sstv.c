// SPDX-License-Identifier: GPL-2.0-only
/* Isolated RX-only SSTV decoder using brainwagon/sstv-ref C DSP.
 * FD 4 is 16 kHz mono signed little-endian PCM. FD 1 emits bounded RGB
 * SSTV_BEGIN/LINE/END pixel events; optional PPM archive is host-local.
 * No TX or PTT output is opened.
 * The upstream source is an explicit opt-in dependency: see README.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "sstv_decode.h"
#include "ppm.h"
#include "martin_modes.h"
#include "scottie_modes.h"
#include "robot_modes.h"
#include "robot_bw_modes.h"
#include "pd_modes.h"

#define RATE 16000
#define READ_SAMPLES 2048
#define SEARCH_PERIOD RATE
#define SEARCH_KEEP (RATE*3)
#define MAX_SECONDS 300
#define MAX_SAMPLES (RATE*MAX_SECONDS)

typedef struct {
   int vis, width, height, system;
   double component_ms, line_ms;
   const char *name;
} sstv_mode_t;
/* Whole-image durations include a conservative small margin. The worker
 * does not wait for EOF (radio RX streams remain connected indefinitely). */
static const sstv_mode_t modes[] = {
   {MARTIN_M1_VIS,MARTIN_M1_WIDTH,MARTIN_M1_HEIGHT,0,MARTIN_M1_COLOR_MS,0,"m1"},
   {MARTIN_M2_VIS,MARTIN_M2_WIDTH,MARTIN_M2_HEIGHT,0,MARTIN_M2_COLOR_MS,0,"m2"},
   {MARTIN_M3_VIS,MARTIN_M3_WIDTH,MARTIN_M3_HEIGHT,0,MARTIN_M3_COLOR_MS,0,"m3"},
   {MARTIN_M4_VIS,MARTIN_M4_WIDTH,MARTIN_M4_HEIGHT,0,MARTIN_M4_COLOR_MS,0,"m4"},
   {SCOTTIE_S1_VIS,SCOTTIE_S1_WIDTH,SCOTTIE_S1_HEIGHT,1,SCOTTIE_S1_COLOR_MS,0,"s1"},
   {SCOTTIE_S2_VIS,SCOTTIE_S2_WIDTH,SCOTTIE_S2_HEIGHT,1,SCOTTIE_S2_COLOR_MS,0,"s2"},
   {SCOTTIE_S3_VIS,SCOTTIE_S3_WIDTH,SCOTTIE_S3_HEIGHT,1,SCOTTIE_S3_COLOR_MS,0,"s3"},
   {SCOTTIE_S4_VIS,SCOTTIE_S4_WIDTH,SCOTTIE_S4_HEIGHT,1,SCOTTIE_S4_COLOR_MS,0,"s4"},
   {ROBOT_12_VIS,ROBOT_12_WIDTH,ROBOT_12_HEIGHT,2,0,ROBOT_12_SYNC_MS+ROBOT_12_PORCH_MS+ROBOT_12_Y_MS+ROBOT_12_C_MS+12,"r12"},
   {ROBOT_24_VIS,ROBOT_24_WIDTH,ROBOT_24_HEIGHT,2,0,ROBOT_24_SYNC_MS+ROBOT_24_PORCH_MS+ROBOT_24_Y_MS+ROBOT_24_C_MS+ROBOT_24_SEP_MS+12,"r24"},
   {ROBOT_36_VIS,ROBOT_36_WIDTH,ROBOT_36_HEIGHT,2,0,ROBOT_36_SYNC_MS+ROBOT_36_PORCH_MS+ROBOT_36_Y_MS+ROBOT_36_C_MS+ROBOT_36_SEP_MS+ROBOT_36_SEP_PORCH_MS+15,"r36"},
   {ROBOT_72_VIS,ROBOT_72_WIDTH,ROBOT_72_HEIGHT,2,0,ROBOT_72_SYNC_MS+ROBOT_72_PORCH_MS+ROBOT_72_Y_MS+ROBOT_72_C_MS+ROBOT_72_SEP_MS+ROBOT_72_SEP_PORCH_MS+15,"r72"},
   {ROBOT_BW8_VIS,ROBOT_BW8_WIDTH,ROBOT_BW8_HEIGHT,3,ROBOT_BW8_Y_MS,ROBOT_BW8_SYNC_MS+ROBOT_BW8_PORCH_MS+ROBOT_BW8_Y_MS,"rb8"},
   {ROBOT_BW12_VIS,ROBOT_BW12_WIDTH,ROBOT_BW12_HEIGHT,3,ROBOT_BW12_Y_MS,ROBOT_BW12_SYNC_MS+ROBOT_BW12_PORCH_MS+ROBOT_BW12_Y_MS,"rb12"},
   {ROBOT_BW24_VIS,ROBOT_BW24_WIDTH,ROBOT_BW24_HEIGHT,3,ROBOT_BW24_Y_MS,ROBOT_BW24_SYNC_MS+ROBOT_BW24_PORCH_MS+ROBOT_BW24_Y_MS,"rb24"},
   {ROBOT_BW36_VIS,ROBOT_BW36_WIDTH,ROBOT_BW36_HEIGHT,3,ROBOT_BW36_Y_MS,ROBOT_BW36_SYNC_MS+ROBOT_BW36_PORCH_MS+ROBOT_BW36_Y_MS,"rb36"},
   {PD50_VIS,PD50_WIDTH,PD50_HEIGHT,4,PD50_COMPONENT_MS,0,"pd50"},
   {PD90_VIS,PD90_WIDTH,PD90_HEIGHT,4,PD90_COMPONENT_MS,0,"pd90"},
   {PD120_VIS,PD120_WIDTH,PD120_HEIGHT,4,PD120_COMPONENT_MS,0,"pd120"},
   {PD160_VIS,PD160_WIDTH,PD160_HEIGHT,4,PD160_COMPONENT_MS,0,"pd160"},
   {PD180_VIS,PD180_WIDTH,PD180_HEIGHT,4,PD180_COMPONENT_MS,0,"pd180"},
   {PD240_VIS,PD240_WIDTH,PD240_HEIGHT,4,PD240_COMPONENT_MS,0,"pd240"}
};
static const sstv_mode_t *mode_for_vis(int id) {
   for (size_t i=0;i<sizeof(modes)/sizeof(modes[0]);i++) {
      if (modes[i].vis==id) { return &modes[i]; }
   }
   return NULL;
}
static size_t image_samples(const sstv_mode_t *m) {
   double ms=0.;
   if (m->system==0) {
      ms=m->height*(MARTIN_SYNC_MS+4*MARTIN_GAP_MS+3*m->component_ms);
   } else if (m->system==1) {
      ms=m->height*(SCOTTIE_SYNC_MS+4*SCOTTIE_GAP_MS+3*m->component_ms);
   } else if (m->system==4) {
      ms=(m->height/2)*(PD_SYNC_MS+5*PD_GAP_MS+4*m->component_ms);
   } else {
      ms=m->height*m->line_ms;
   }
   /* The VIS detector's start is after the header; allow trailing slack. */
   ms+=1500.;
   size_t count=(size_t)ceil(ms*RATE/1000.);
   return count>MAX_SAMPLES?MAX_SAMPLES:count;
}
static int decode_image(const sstv_mode_t *mode,float *samples,size_t count,
                        unsigned char *pixels) {
   if (count>INT_MAX) { return 1; }
   if (mode->system==0) {
      return decode_martin(samples,(int)count,RATE,mode->width,mode->height,mode->component_ms,pixels);
   }
   if (mode->system==1) {
      return decode_scottie(samples,(int)count,RATE,mode->width,mode->height,mode->component_ms,pixels);
   }
   if (mode->system==2) {
      return decode_robot_color(samples,(int)count,RATE,mode->width,mode->height,mode->name,pixels);
   }
   if (mode->system==3) {
      double sync=mode->line_ms-mode->component_ms;
      return decode_robot_bw(samples,(int)count,RATE,mode->width,mode->height,
                             mode->component_ms,0.,sync,pixels);
   }
   return decode_pd(samples,(int)count,RATE,mode->width,mode->height,mode->component_ms,pixels);
}
/* Create an XDG directory hierarchy without assuming ~/.local exists.
 * Refuse existing non-directory path components. */
static int mkdir_tree(const char *path) {
   if (!path || *path!='/') { return -1; }
   char copy[PATH_MAX];
   if (snprintf(copy,sizeof(copy),"%s",path)>=(int)sizeof(copy)) { return -1; }
   for (char *p=copy+1;;p++) {
      if (*p!='/' && *p!=0) { continue; }
      char saved=*p;
      *p=0;
      if (*copy && mkdir(copy,0700)<0 && errno!=EEXIST) { return -1; }
      struct stat st;
      if (stat(copy,&st)<0 || !S_ISDIR(st.st_mode)) { return -1; }
      *p=saved;
      if (!saved) { break; }
   }
   return 0;
}
static int make_dir(char *out,size_t capacity) {
   const char *base=getenv("XDG_DATA_HOME");
   char fallback[PATH_MAX];
   if (!base || base[0]!='/') {
      const char *home=getenv("HOME");
      if (!home || home[0]!='/') { return -1; }
      if (snprintf(fallback,sizeof(fallback),"%s/.local/share",home)>=(int)sizeof(fallback)) { return -1; }
      base=fallback;
   }
   char root[PATH_MAX];
   if (snprintf(root,sizeof(root),"%s/rustyrig",base)>=(int)sizeof(root)) { return -1; }
   if (mkdir_tree(base)<0 || mkdir_tree(root)<0 ||
       snprintf(out,capacity,"%s/sstv",root)>=(int)capacity ||
       mkdir_tree(out)<0) { return -1; }
   return 0;
}
/* Limit each record below the existing 256-byte SOCK_SEQPACKET worker IPC
 * receive size. 32 RGB pixels = 192 hex chars plus a bounded header. */
static void publish_rgb(const sstv_mode_t *mode,const unsigned char *image,
                        unsigned long id) {
   static const char digits[]="0123456789abcdef";
   printf("SSTV_BEGIN %lu %d %d %d %s\n",
          id,mode->width,mode->height,mode->vis,mode->name);
   fflush(stdout);
   for(unsigned row=0;row<(unsigned)mode->height;row++) {
      const unsigned char *src=image+(size_t)row*(size_t)mode->width*3;
      for(unsigned offset=0;offset<(unsigned)mode->width;offset+=32) {
         unsigned count=(unsigned)mode->width-offset;
         if(count>32)count=32;
         char hex[32*6+1];
         for(unsigned i=0;i<count*3;i++) {
            unsigned char value=src[(size_t)offset*3+i];
            hex[2*i]=digits[value>>4];
            hex[2*i+1]=digits[value&15];
         }
         hex[count*6]=0;
         printf("SSTV_LINE %lu %u %d %u %u %s\n",
                id,row,mode->width,offset,count,hex);
         fflush(stdout); /* one IPC packet per bounded fragment */
      }
   }
   printf("SSTV_END %lu\n",id);
   fflush(stdout);
}
static void publish_image(const sstv_mode_t *mode,float *samples,size_t count,
                          const char *directory,unsigned long serial) {
   size_t bytes=(size_t)mode->width*(size_t)mode->height*3;
   unsigned char *image=calloc(1,bytes);
   if(!image)return;
   if(decode_image(mode,samples,count,image)==0) {
      publish_rgb(mode,image,serial);
      if(directory) {
         char path[PATH_MAX];
         if(snprintf(path,sizeof(path),"%s/sstv-%s-%ld-%lu.ppm",
                     directory,mode->name,(long)time(NULL),serial)<(int)sizeof(path) &&
            write_ppm(path,mode->width,mode->height,image)!=0)
            fprintf(stderr,"rrmodem-sstv: optional archive failed\n");
      }
   } else {
      fprintf(stderr,"rrmodem-sstv: decode failed for %s\n",mode->name);
   }
   free(image);
}
int main(void) {
   char directory[PATH_MAX];
   const char *archive=getenv("RR_SSTV_ARCHIVE");
   const char *output_directory=NULL;
   if(archive && !strcmp(archive,"1")) {
      if(make_dir(directory,sizeof(directory))<0) {
         fprintf(stderr,"rrmodem-sstv: cannot create archive directory\n");
         return 1;
      }
      output_directory=directory;
   }
   float *buffer=malloc(MAX_SAMPLES*sizeof(*buffer));
   if (!buffer) { return 1; }
   size_t length=0, last_probe=0, expected=0;
   const sstv_mode_t *active=NULL;
   unsigned long serial=0;
   unsigned char raw[READ_SAMPLES*2+1];
   unsigned char left=0;
   int pending=0;
   for (;;) {
      ssize_t bytes=read(4,raw,sizeof(raw));
      if (bytes==0) { break; }
      if (bytes<0) {
         if (errno==EINTR) { continue; }
         break;
      }
      for (ssize_t i=0;i<bytes;i++) {
         if (!pending) {
            left=raw[i];
            pending=1;
            continue;
         }
         int16_t pcm=(int16_t)((unsigned)left|((unsigned)raw[i]<<8));
         pending=0;
         if (length==MAX_SAMPLES) {
            /* Never grow without bound on malformed or endless input. */
            memmove(buffer,buffer+RATE,(MAX_SAMPLES-RATE)*sizeof(*buffer));
            length-=RATE;
            last_probe=0;
            active=NULL;
         }
         buffer[length++]=(float)pcm/32768.f;
      }
      if (!active && length>=SEARCH_KEEP &&
          (last_probe==0 || length-last_probe>=SEARCH_PERIOD)) {
         last_probe=length;
         VISResult vis=find_vis_header(buffer,(int)length,RATE);
         if (vis.found && vis.start_sample>0 && (size_t)vis.start_sample<length) {
            const sstv_mode_t *detected=mode_for_vis(vis.mode_id);
            if (detected) {
               size_t offset=(size_t)vis.start_sample;
               memmove(buffer,buffer+offset,(length-offset)*sizeof(*buffer));
               length-=offset;
               active=detected;
               expected=image_samples(active);
               fprintf(stderr,"rrmodem-sstv: detected %s (VIS %d)\n",
                       active->name,vis.mode_id);
            }
         }
         if (!active && length>SEARCH_KEEP*2) {
            memmove(buffer,buffer+length-SEARCH_KEEP,SEARCH_KEEP*sizeof(*buffer));
            length=SEARCH_KEEP;
            last_probe=0;
         }
      }
      if (active && length>=expected) {
         publish_image(active,buffer,length,output_directory,++serial);
         /* Keep the tail for another VIS, without decoding the same image. */
         size_t keep=length>RATE?RATE:length;
         memmove(buffer,buffer+length-keep,keep*sizeof(*buffer));
         length=keep;
         active=NULL;
         expected=0;
         last_probe=0;
      }
   }
   free(buffer);
   return 0;
}
