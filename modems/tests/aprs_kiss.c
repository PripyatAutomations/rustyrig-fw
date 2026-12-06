// SPDX-License-Identifier: GPL-2.0-only
#include "../aprs/kiss.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef struct {
   uint8_t command, bytes[RR_APRS_KISS_MAX_FRAME];
   size_t len;
   unsigned called;
} sink_t;
static void recv_frame(void *ctx, uint8_t command, const uint8_t *frame, size_t n) {
   sink_t *s = ctx;
   assert(n <= sizeof(s->bytes));
   s->command = command;
   s->len = n;
   s->called++;
   memcpy(s->bytes, frame, n);
}
static void address(uint8_t *dst, const char *call, bool last) {
   for (unsigned i = 0; i < 6; i++) {
      unsigned char c = i < strlen(call) ? (unsigned char)call[i] : ' ';
      dst[i] = (uint8_t)(c << 1);
   }
   dst[6] = (uint8_t)(0x60u | (last ? 1u : 0u));
}
int main(void) {
   const uint8_t packet[] = {0x82, 0xa0, 0x00, 0xc0, 0xdb, 0x00, 0xff};
   uint8_t wire[80];
   size_t len = rr_aprs_kiss_encode(0, packet, sizeof(packet), wire, sizeof(wire));
   assert(len == 12);
   assert(!rr_aprs_kiss_encode(0, packet, sizeof(packet), wire, len - 1));
   rr_aprs_kiss_decoder_t d = {0};
   sink_t sink = {0};
   for (size_t i = 0; i < len; i++) {
      rr_aprs_kiss_feed(&d, wire + i, 1, recv_frame, &sink);
   }
   assert(sink.called == 1 && sink.command == 0);
   assert(sink.len == sizeof(packet) && memcmp(packet, sink.bytes, sizeof(packet)) == 0);
   /* A parameter command (nonzero nibble) remains distinguishable. */
   len = rr_aprs_kiss_encode(0x11, packet, sizeof(packet), wire, sizeof(wire));
   rr_aprs_kiss_feed(&d, wire, len, recv_frame, &sink);
   assert(sink.called == 2 && sink.command == 0x11);
   /* Malformed escape and oversize frames must not dispatch. */
   const uint8_t invalid[] = {0xc0, 0, 0xdb, 0x20, 0xc0};
   rr_aprs_kiss_feed(&d, invalid, sizeof(invalid), recv_frame, &sink);
   assert(sink.called == 2 && d.dropped > 0);
   uint8_t huge[RR_APRS_KISS_MAX_FRAME + 32];
   memset(huge, 'A', sizeof(huge));
   huge[0] = 0xc0;
   huge[1] = 0;
   huge[sizeof(huge) - 1] = 0xc0;
   rr_aprs_kiss_feed(&d, huge, sizeof(huge), recv_frame, &sink);
   assert(sink.called == 2 && d.dropped > 1);
   /* Incomplete frames never dispatch. */
   const uint8_t partial[] = {0xc0, 0, 0x01};
   rr_aprs_kiss_feed(&d, partial, sizeof(partial), recv_frame, &sink);
   assert(sink.called == 2);
   uint8_t ax25[96] = {0};
   address(ax25, "APRS", false);
   address(ax25 + 7, "N0CALL", true);
   ax25[14] = 0x03;
   ax25[15] = 0xf0;
   const char *info = "!4903.50N/07201.75W-Test";
   memcpy(ax25 + 16, info, strlen(info));
   char decoded[160];
   assert(rr_aprs_ax25_ui_text(ax25, 16 + strlen(info), decoded, sizeof(decoded)));
   assert(!strcmp(decoded, "N0CALL>APRS:!4903.50N/07201.75W-Test"));
   /* Digipeater addresses and SSIDs must survive KISS -> TNC2. */
   uint8_t via[112] = {0};
   address(via, "APRS", false);
   address(via + 7, "N0CALL", false);
   via[13] |= (9u << 1);
   address(via + 14, "WIDE1", true);
   via[20] |= (1u << 1);
   via[21] = 0x03;
   via[22] = 0xf0;
   memcpy(via + 23, info, strlen(info));
   assert(rr_aprs_ax25_ui_text(via, 23 + strlen(info), decoded, sizeof(decoded)));
   assert(!strcmp(decoded, "N0CALL-9>APRS,WIDE1-1:!4903.50N/07201.75W-Test"));
   ax25[15] = 0xcf;
   assert(!rr_aprs_ax25_ui_text(ax25, 16 + strlen(info), decoded, sizeof(decoded)));
   ax25[15] = 0xf0;
   ax25[17] = 0x00;
   assert(!rr_aprs_ax25_ui_text(ax25, 16 + strlen(info), decoded, sizeof(decoded)));
   puts("PASS: APRS binary KISS framing, escapes, incremental input and rejection");
   return 0;
}
