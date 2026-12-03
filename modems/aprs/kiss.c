// SPDX-License-Identifier: GPL-2.0-only
#include "kiss.h"
#include <string.h>
void rr_aprs_kiss_reset(rr_aprs_kiss_decoder_t *d) {
   if(d)memset(d,0,sizeof(*d));
}
void rr_aprs_kiss_feed(rr_aprs_kiss_decoder_t *d,const uint8_t *data,
   size_t n,rr_aprs_kiss_frame_fn callback,void *ctx) {
   if(!d || (n && !data))return;
   for(size_t i=0;i<n;i++) {
      uint8_t c=data[i];
      if(c==RR_APRS_KISS_FEND) {
         if(d->active && !d->overflow && !d->escape && d->len>1 &&
            callback)callback(ctx,d->buf[0],d->buf+1,d->len-1);
         else if(d->overflow || d->escape)d->dropped++;
         d->active=true;d->escape=false;d->overflow=false;d->len=0;
         continue;
      }
      if(!d->active || d->overflow)continue;
      if(d->escape) {
         d->escape=false;
         if(c==RR_APRS_KISS_TFEND)c=RR_APRS_KISS_FEND;
         else if(c==RR_APRS_KISS_TFESC)c=RR_APRS_KISS_FESC;
         else {d->overflow=true;continue;}
      } else if(c==RR_APRS_KISS_FESC) {
         d->escape=true;continue;
      }
      if(d->len>=sizeof(d->buf)) {
         d->overflow=true;continue;
      }
      d->buf[d->len++]=c;
   }
}
size_t rr_aprs_kiss_encode(uint8_t cmd,const uint8_t *frame,size_t n,
                            uint8_t *out,size_t capacity) {
   if(!out || !frame || !n || n+1>RR_APRS_KISS_MAX_FRAME ||
      capacity<3)return 0;
   /* Preflight to prevent partially written/invalid packets. */
   size_t needed=3;
   if(cmd==RR_APRS_KISS_FEND || cmd==RR_APRS_KISS_FESC)needed++;
   for(size_t i=0;i<n;i++)
      needed+=frame[i]==RR_APRS_KISS_FEND ||
              frame[i]==RR_APRS_KISS_FESC ?2u:1u;
   if(needed>capacity)return 0;
   size_t j=0;out[j++]=RR_APRS_KISS_FEND;
   for(size_t i=0;i<=n;i++) {
      uint8_t c=i?frame[i-1]:cmd;
      if(c==RR_APRS_KISS_FEND || c==RR_APRS_KISS_FESC) {
         out[j++]=RR_APRS_KISS_FESC;
         out[j++]=c==RR_APRS_KISS_FEND?
            RR_APRS_KISS_TFEND:RR_APRS_KISS_TFESC;
      } else out[j++]=c;
   }
   out[j++]=RR_APRS_KISS_FEND;
   return j;
}
