// SPDX-License-Identifier: GPL-2.0-only
#include "../aprs/kiss.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef struct {
   uint8_t command,bytes[RR_APRS_KISS_MAX_FRAME];
   size_t len;
   unsigned called;
} sink_t;
static void recv_frame(void *ctx,uint8_t command,
                       const uint8_t *frame,size_t n) {
   sink_t *s=ctx;
   assert(n<=sizeof(s->bytes));
   s->command=command;s->len=n;s->called++;
   memcpy(s->bytes,frame,n);
}
int main(void) {
   const uint8_t packet[]={0x82,0xa0,0x00,0xc0,0xdb,0x00,0xff};
   uint8_t wire[80];
   size_t len=rr_aprs_kiss_encode(0,packet,sizeof(packet),
                                  wire,sizeof(wire));
   assert(len==13);
   assert(!rr_aprs_kiss_encode(0,packet,sizeof(packet),wire,len-1));
   rr_aprs_kiss_decoder_t d={0};sink_t sink={0};
   for(size_t i=0;i<len;i++)
      rr_aprs_kiss_feed(&d,wire+i,1,recv_frame,&sink);
   assert(sink.called==1 && sink.command==0);
   assert(sink.len==sizeof(packet) &&
          memcmp(packet,sink.bytes,sizeof(packet))==0);
   /* A parameter command (nonzero nibble) remains distinguishable. */
   len=rr_aprs_kiss_encode(0x11,packet,sizeof(packet),
                           wire,sizeof(wire));
   rr_aprs_kiss_feed(&d,wire,len,recv_frame,&sink);
   assert(sink.called==2 && sink.command==0x11);
   /* Malformed escape and oversize frames must not dispatch. */
   const uint8_t invalid[]={0xc0,0,0xdb,0x20,0xc0};
   rr_aprs_kiss_feed(&d,invalid,sizeof(invalid),recv_frame,&sink);
   assert(sink.called==2 && d.dropped>0);
   uint8_t huge[RR_APRS_KISS_MAX_FRAME+32];
   memset(huge,'A',sizeof(huge));huge[0]=0xc0;
   huge[1]=0;huge[sizeof(huge)-1]=0xc0;
   rr_aprs_kiss_feed(&d,huge,sizeof(huge),recv_frame,&sink);
   assert(sink.called==2 && d.dropped>1);
   /* Incomplete frames never dispatch. */
   const uint8_t partial[]={0xc0,0,0x01};
   rr_aprs_kiss_feed(&d,partial,sizeof(partial),recv_frame,&sink);
   assert(sink.called==2);
   puts("PASS: APRS binary KISS framing, escapes, incremental input and rejection");
   return 0;
}
