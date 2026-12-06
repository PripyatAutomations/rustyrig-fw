// SPDX-License-Identifier: GPL-2.0-only
#include "kiss.h"
#include <string.h>
#include <stdio.h>
void rr_aprs_kiss_reset(rr_aprs_kiss_decoder_t *d) {
   if (d) {
      memset(d, 0, sizeof(*d));
   }
}
void rr_aprs_kiss_feed(rr_aprs_kiss_decoder_t *d, const uint8_t *data, size_t n, rr_aprs_kiss_frame_fn callback, void *ctx) {
   if (!d || (n && !data)) {
      return;
   }
   for (size_t i = 0; i < n; i++) {
      uint8_t c = data[i];
      if (c == RR_APRS_KISS_FEND) {
         if (d->active && !d->overflow && !d->escape && d->len > 1 && callback) {
            callback(ctx, d->buf[0], d->buf + 1, d->len - 1);
         } else if (d->overflow || d->escape) {
            d->dropped++;
         }
         d->active = true;
         d->escape = false;
         d->overflow = false;
         d->len = 0;
         continue;
      }
      if (!d->active || d->overflow) {
         continue;
      }
      if (d->escape) {
         d->escape = false;
         if (c == RR_APRS_KISS_TFEND) {
            c = RR_APRS_KISS_FEND;
         } else if (c == RR_APRS_KISS_TFESC) {
            c = RR_APRS_KISS_FESC;
         } else {
            d->overflow = true;
            continue;
         }
      } else if (c == RR_APRS_KISS_FESC) {
         d->escape = true;
         continue;
      }
      if (d->len >= sizeof(d->buf)) {
         d->overflow = true;
         continue;
      }
      d->buf[d->len++] = c;
   }
}
size_t rr_aprs_kiss_encode(uint8_t cmd, const uint8_t *frame, size_t n, uint8_t *out, size_t capacity) {
   if (!out || !frame || !n || n + 1 > RR_APRS_KISS_MAX_FRAME || capacity < 3) {
      return 0;
   }
   /* Preflight to prevent partially written/invalid packets. */
   size_t needed = 3;
   if (cmd == RR_APRS_KISS_FEND || cmd == RR_APRS_KISS_FESC) {
      needed++;
   }
   for (size_t i = 0; i < n; i++) {
      needed += frame[i] == RR_APRS_KISS_FEND || frame[i] == RR_APRS_KISS_FESC ? 2u : 1u;
   }
   if (needed > capacity) {
      return 0;
   }
   size_t j = 0;
   out[j++] = RR_APRS_KISS_FEND;
   for (size_t i = 0; i <= n; i++) {
      uint8_t c = i ? frame[i - 1] : cmd;
      if (c == RR_APRS_KISS_FEND || c == RR_APRS_KISS_FESC) {
         out[j++] = RR_APRS_KISS_FESC;
         out[j++] = c == RR_APRS_KISS_FEND ? RR_APRS_KISS_TFEND : RR_APRS_KISS_TFESC;
      } else {
         out[j++] = c;
      }
   }
   out[j++] = RR_APRS_KISS_FEND;
   return j;
}

/* AX.25 addresses carry shifted ASCII with the seventh octet holding
 * the SSID and end-of-address bit. Only unnumbered information (UI)
 * frames with PID 0xF0 are APRS text candidates. */
static bool ax25_address(const uint8_t *p, char *dst, size_t cap) {
   char call[7];
   unsigned count = 0;
   for (unsigned i = 0; i < 6; i++) {
      uint8_t c = p[i] >> 1;
      if (c == ' ' && !count) {
         continue;
      }
      if (c == ' ') {
         for (unsigned j = i + 1; j < 6; j++) {
            if ((p[j] >> 1) != ' ') {
               return false;
            }
         }
         break;
      }
      if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
         return false;
      }
      call[count++] = (char)c;
   }
   if (!count) {
      return false;
   }
   call[count] = 0;
   unsigned ssid = (unsigned)(p[6] >> 1) & 0x0fu;
   int n = ssid ? snprintf(dst, cap, "%s-%u", call, ssid) : snprintf(dst, cap, "%s", call);
   return n > 0 && (size_t)n < cap;
}
bool rr_aprs_ax25_ui_text(const uint8_t *frame, size_t len, char *out, size_t cap) {
   if (!frame || !out || cap < 24 || len < 16) {
      return false;
   }
   char dest[20], source[20];
   if (!ax25_address(frame, dest, sizeof(dest)) || !ax25_address(frame + 7, source, sizeof(source))) {
      return false;
   }
   size_t pos = 14;
   char via[128] = "";
   bool last = frame[13] & 1u;
   unsigned count = 0;
   while (!last) {
      if (count++ >= 8 || pos + 7 > len) {
         return false;
      }
      char digit[20];
      if (!ax25_address(frame + pos, digit, sizeof(digit))) {
         return false;
      }
      size_t used = strlen(via);
      int n = snprintf(via + used, sizeof(via) - used, ",%s", digit);
      if (n < 0 || (size_t)n >= sizeof(via) - used) {
         return false;
      }
      last = frame[pos + 6] & 1u;
      pos += 7;
   }
   if (pos + 2 >= len || frame[pos] != 0x03 || frame[pos + 1] != 0xf0) {
      return false;
   }
   pos += 2;
   size_t used = 0;
   int prefix = snprintf(out, cap, "%s>%s%s:", source, dest, via);
   if (prefix < 0 || (size_t)prefix >= cap) {
      return false;
   }
   used = (size_t)prefix;
   for (; pos < len; pos++) {
      uint8_t c = frame[pos];
      if (c == '\r' || c == '\n') {
         break;
      }
      if (c < 32 || c > 126 || used + 1 >= cap) {
         return false;
      }
      out[used++] = (char)c;
   }
   if (used == (size_t)prefix) {
      return false;
   }
   out[used] = 0;
   return true;
}
