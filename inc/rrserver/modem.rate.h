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
   } else if((cmd=strstr(command,"rrmodem-multimon "))) {
      if(cmd!=command && cmd[-1]!='/' && cmd[-1]!=' ')return 0;
      cmd+=strlen("rrmodem-multimon ");
      const char *rate=strrchr(cmd,' ');
      if(!rate || rate==cmd)return 0;
      /* Exactly one mode token before the native PCM rate. */
      for(const char *p=cmd;p<rate;p++)
         if(*p==' ' || *p=='\t')return 0;
      cmd=rate+1;
   } else if((cmd=strstr(command,"rrmodem-navtex "))) {
      if(cmd!=command && cmd[-1]!='/' && cmd[-1]!=' ')return 0;
      cmd+=strlen("rrmodem-navtex ");
      const char *mode_end=strchr(cmd,' ');
      if(!mode_end || mode_end==cmd)return 0;
      size_t n=(size_t)(mode_end-cmd);
      if(!((n==7 && !strncmp(cmd,"SITOR-B",7)) ||
           (n==8 && !strncmp(cmd,"SITOR-BR",8))))return 0;
      const char *rate=strchr(mode_end+1,' ');
      if(!rate || rate==mode_end+1)return 0;
      for(const char *p=mode_end+1;p<rate;p++)
         if(*p<'0' || *p>'9')return 0;
      cmd=rate+1;
   } else if((cmd=strstr(command,"rrmodem-mfsk "))) {
      if(cmd!=command && cmd[-1]!='/' && cmd[-1]!=' ')return 0;
      cmd+=strlen("rrmodem-mfsk ");
      /* MFSK16 MODE CENTER_HZ RATE, no arbitrary extra tokens. */
      const char *end=strchr(cmd,' ');
      if(!end || end==cmd)return 0;
      if((end-cmd)!=6 && (end-cmd)!=7)return 0;
      if(strncmp(cmd,"MFSK16",6) || ((end-cmd)==7 && cmd[6]!='R'))return 0;
      const char *rate=strchr(end+1,' ');
      if(!rate || rate==end+1)return 0;
      for(const char *p=end+1;p<rate;p++)
         if(*p<'0' || *p>'9')return 0;
      cmd=rate+1;
   } else if((cmd=strstr(command,"rrmodem-hell "))) {
      if(cmd!=command && cmd[-1]!='/' && cmd[-1]!=' ')return 0;
      cmd+=strlen("rrmodem-hell ");
      /* FeldHell CENTER_HZ RATE. Exactly one decimal center argument. */
      const char *end=strchr(cmd,' ');
      if(!end || end==cmd || !end[1] || strchr(end+1,' '))return 0;
      for(const char *p=cmd;p<end;p++)
         if(*p<'0' || *p>'9')return 0;
      cmd=end+1;
   } else {
      cmd=strstr(command,"rrmodem-rtty ");
      if(!cmd || (cmd!=command && cmd[-1]!='/' && cmd[-1]!=' '))return 0;
      cmd+=strlen("rrmodem-rtty ");
      /* RTTY MODE MARK_HZ RATE; no shell expressions or extra tokens. */
      const char *mode_end=strchr(cmd,' ');
      const char *rate=strrchr(cmd,' ');
      if(!mode_end || mode_end==cmd || !rate ||
         mode_end>=rate || mode_end+1==rate)return 0;
      for(const char *p=mode_end+1;p<rate;p++)
         if(*p<'0' || *p>'9')return 0;
      cmd=rate+1;
   }
   if(!strcmp(cmd,"44100"))return 44100;
   if(!strcmp(cmd,"48000"))return 48000;
   return 0;
}
#endif
