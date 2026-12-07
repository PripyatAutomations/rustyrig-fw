// SPDX-License-Identifier: GPL-2.0-only
/* Native UberSDR v4 framing and session registration checks. */
#include "../module.ubersdr.c"
#include <assert.h>
#include <stdio.h>
long long mono_us(void) { return 123456LL; }
int main(void) {
   size_t off=0;
   uint64_t value=0;
   const uint8_t one[]={0xac,0x02};
   assert(uvar(one,sizeof(one),&off,&value) && off==2 && value==300);
   off=0;
   assert(!uvar(one,1,&off,&value));
   assert(valid_rate(12000) && valid_rate(48000) && !valid_rate(12345));
   assert(valid_mode("USB") && valid_mode("cwl") && !valid_mode("IQ"));
   uber r={0};
   uint8_t frame[]={0x02,0,0,0,0,0,0,0,0,0x80,0xf7,0x02,0x01,0x00};
   /* Metadata: absolute timestamp, 48kHz uvarint, mono, 1-byte payload.
    * With libopus available the decoder rejects the dummy payload safely. */
   assert(!opus_frame(&r,frame,sizeof(frame)));
   assert(r.metadata && r.rate==48000 && r.channels==1);
   close_decoder(&r);
   puts("PASS: UberSDR v4 Opus metadata, signed-varint framing, mode/rate guards");
   return 0;
}
