// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_APRS_KISS_H
#define RR_APRS_KISS_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#define RR_APRS_KISS_MAX_FRAME 2048u
#define RR_APRS_KISS_FEND 0xc0u
#define RR_APRS_KISS_FESC 0xdbu
#define RR_APRS_KISS_TFEND 0xdcu
#define RR_APRS_KISS_TFESC 0xddu
/* Packet callback receives the KISS channel/command separately.
 * Command 0 means a complete raw AX.25 frame. Reject other commands
 * at the application boundary; they are modem parameters, not packets. */
typedef void (*rr_aprs_kiss_frame_fn)(void *ctx,uint8_t command,
                                     const uint8_t *frame,size_t len);
typedef struct {
   uint8_t buf[RR_APRS_KISS_MAX_FRAME];
   size_t len;
   bool active,escape,overflow;
   unsigned dropped;
} rr_aprs_kiss_decoder_t;
void rr_aprs_kiss_reset(rr_aprs_kiss_decoder_t *decoder);
void rr_aprs_kiss_feed(rr_aprs_kiss_decoder_t *decoder,
                       const uint8_t *bytes,size_t len,
                       rr_aprs_kiss_frame_fn callback,void *ctx);
/* Encodes complete payload incl. KISS command, with standard escaping;
 * returns zero for insufficient output space or oversized frames. */
size_t rr_aprs_kiss_encode(uint8_t command,const uint8_t *frame,size_t len,
                           uint8_t *out,size_t capacity);
/* Convert a received AX.25 UI/APRS payload to a bounded TNC2 text line.
 * Reject non-UI/control or nonprintable frames; never invent a callsign. */
bool rr_aprs_ax25_ui_text(const uint8_t *frame,size_t len,
                          char *out,size_t capacity);
#endif
