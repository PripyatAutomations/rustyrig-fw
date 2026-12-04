// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_SERVER_MODEM_RATE_H
#define RR_SERVER_MODEM_RATE_H
#include <string.h>

/* The last worker argument declares genuine capture PCM clock, not an
 * upsampled 16k stream. Keep this pure so parser validation can run without
 * a live server, radio, or DSP worker. */
static inline unsigned rr_modem_hq_rate_from_command(const char *command) {
   if(!command)return 0;
   const char *cmd=strstr(command,"rrmodem-aprs 9600 ");
   if(cmd) {
      if(cmd!=command && cmd[-1]!='/' && cmd[-1]!=' ')return 0;
      cmd+=strlen("rrmodem-aprs 9600 ");
   } else {
      cmd=strstr(command,"rrmodem-multimon ");
      if(!cmd)return 0;
      if(cmd!=command && cmd[-1]!='/' && cmd[-1]!=' ')return 0;
      cmd+=strlen("rrmodem-multimon ");
      const char *rate=strrchr(cmd,' ');
      if(!rate || rate==cmd)return 0;
      /* Exactly one mode token before the native PCM rate. */
      for(const char *p=cmd;p<rate;p++)
         if(*p==' ' || *p=='\t')return 0;
      cmd=rate+1;
   }
   if(!strcmp(cmd,"44100"))return 44100;
   if(!strcmp(cmd,"48000"))return 48000;
   return 0;
}
#endif
