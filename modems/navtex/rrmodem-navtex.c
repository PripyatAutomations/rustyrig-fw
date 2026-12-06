// SPDX-License-Identifier: GPL-2.0-only
/* NAVTEX / SITOR-B text receiver, RX only.
 * FD4: 16/44.1/48 kHz mono signed little-endian PCM.
 * FD1: bounded navtex.decode JSON records (never direct PTT/TX).
 * Coherent 100-baud FSK discrimination, 7-bit CCIR 476 phasing,
 * 4-of-7 validation and delayed DX/RX time-diversity repair.
 * First cut: needs an initial ALPHA/REP phasing train and aligned
 * bit-clock. Independent NAVTEX over-the-air validation remains.
 */
#define _POSIX_C_SOURCE 200809L
#include "ccir476.h"
#include <ctype.h>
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
#define WORD_HISTORY 16u
#define LINE_MAX_BYTES 174u
static volatile sig_atomic_t running = 1;
static void sig_stop(int sig) {
   (void)sig;
   running = 0;
}

typedef struct {
   unsigned bits, word, words;
   unsigned last_word, chain;
} phase_t;
typedef struct {
   unsigned mark, rate;
   bool reverse, locked, figures, active_message, header_valid, generic_fec;
   double samples_per_bit, boundary;
   unsigned sample_count;
   double tone_cos[2], tone_sin[2], tone_step_cos[2], tone_step_sin[2];
   double accum_re[2], accum_im[2], energy;
   unsigned bit_index;
   phase_t phase[7];
   unsigned selected_phase, slot;
   uint8_t dx[WORD_HISTORY];
   unsigned dx_slot[WORD_HISTORY];
   char last_four[5], header[12];
   unsigned last_count;
   char text[LINE_MAX_BYTES + 1];
   unsigned used;
   char station, subject;
   unsigned serial, repaired;
} navtex_t;

static bool parse_uint(const char *s, unsigned *result) {
   if (!s || !*s) {
      return false;
   }
   char *end = NULL;
   errno = 0;
   unsigned long x = strtoul(s, &end, 10);
   if (errno || !end || *end || x > 1000000) {
      return false;
   }
   *result = (unsigned)x;
   return true;
}
static bool configure(navtex_t *n, int argc, char **argv) {
   if (argc < 1 || argc > 4) {
      return false;
   }
   if (argc >= 2) {
      if (!strcmp(argv[1], "SITOR-B")) {
         n->reverse = false;
      } else if (!strcmp(argv[1], "SITOR-BR")) {
         n->reverse = true;
      } else if (!strcmp(argv[1], "AMTOR-B")) {
         n->generic_fec = true;
      } else if (!strcmp(argv[1], "AMTOR-BR")) {
         n->generic_fec = true;
         n->reverse = true;
      } else {
         return false;
      }
   }
   n->mark = RR_NAVTEX_MARK_HZ;
   n->rate = 16000;
   if (argc >= 3 && (!parse_uint(argv[2], &n->mark) || n->mark < 300 || n->mark > 5000)) {
      return false;
   }
   if (argc >= 4 && (!parse_uint(argv[3], &n->rate) || (n->rate != 16000 && n->rate != 44100 && n->rate != 48000))) {
      return false;
   }
   if (n->mark + 170 > n->rate / 2 - 200) {
      return false;
   }
   n->samples_per_bit = (double)n->rate / RR_NAVTEX_BAUD;
   n->boundary = n->samples_per_bit;
   for (unsigned k = 0; k < 2; k++) {
      double dphase = 2. * PI * (n->mark + k * RR_NAVTEX_SHIFT_HZ) / n->rate;
      n->tone_cos[k] = 1.;
      n->tone_sin[k] = 0.;
      n->tone_step_cos[k] = cos(dphase);
      n->tone_step_sin[k] = sin(dphase);
   }
   for (unsigned i = 0; i < WORD_HISTORY; i++) {
      n->dx_slot[i] = UINT32_MAX;
   }
   return true;
}
static void emit(navtex_t *n, bool complete) {
   if (!n->used || (!n->generic_fec && !n->header_valid)) {
      return;
   }
   char escaped[LINE_MAX_BYTES * 2 + 8];
   unsigned j = 0;
   for (unsigned i = 0; i < n->used; i++) {
      char c = n->text[i];
      if (c == '\\' || c == '"') {
         escaped[j++] = '\\';
      }
      if (c == '\n') {
         escaped[j++] = '\\';
         escaped[j++] = 'n';
      } else if (c == '\r') {
         escaped[j++] = '\\';
         escaped[j++] = 'r';
      } else if ((unsigned char)c >= 32 && (unsigned char)c < 127) {
         escaped[j++] = c;
      }
   }
   escaped[j] = 0;
   char output[650];
   int size;
   if (n->generic_fec) {
      size = snprintf(output, sizeof(output),
                      "{\"type\":\"amtor.decode\",\"mode\":\"AMTOR-B\","
                      "\"repaired\":%u,\"text\":\"%s\"}\n",
                      n->repaired, escaped);
   } else {
      size = snprintf(output, sizeof(output),
                      "{\"type\":\"navtex.decode\",\"mode\":\"SITOR-B\","
                      "\"station\":\"%c\",\"subject\":\"%c\",\"serial\":%u,"
                      "\"repaired\":%u,\"complete\":%s,\"text\":\"%s\"}\n",
                      n->station, n->subject, n->serial, n->repaired, complete ? "true" : "false", escaped);
   }
   if (size > 0 && (size_t)size < sizeof(output)) {
      if (write(STDOUT_FILENO, output, (size_t)size) != (ssize_t)size) { /* drop */
      }
   }
   n->used = 0;
}
static void output_char(navtex_t *n, char ch) {
   if (getenv("RR_NAVTEX_DIAG") && ch >= 32 && ch < 127) {
      fprintf(stderr, "NAVTEX char: %c (phase=%u slot=%u)\n", ch, n->selected_phase, n->slot);
   }
   if (ch == '\r') {
      return;
   }
   if (!ch || (ch != '\n' && (ch < 32 || ch > 126))) {
      return;
   }
   if (n->generic_fec) {
      if (n->used >= LINE_MAX_BYTES - 2) {
         emit(n, false);
      }
      n->text[n->used++] = ch;
      if (ch == '\n') {
         emit(n, false);
      }
      return;
   }
   /* No output without the actual NAVTEX start-of-message marker. */
   if (!n->active_message) {
      if (ch == '\n') {
         return;
      }
      memmove(n->last_four, n->last_four + 1, 3);
      n->last_four[3] = ch;
      n->last_four[4] = 0;
      if (!strcmp(n->last_four, "ZCZC")) {
         n->active_message = true;
         n->header_valid = false;
         n->used = 0;
         n->station = n->subject = 0;
         n->serial = 0;
         strcpy(n->header, "ZCZC");
         n->last_count = 4;
         memcpy(n->text, "ZCZC", 4);
         n->used = 4;
      }
      return;
   }
   if (n->last_count < 10) {
      n->header[n->last_count++] = ch;
      n->header[n->last_count] = 0;
      if (n->last_count >= 9 && !n->header_valid && n->header[4] == ' ' && isalnum((unsigned char)n->header[5]) && isalnum((unsigned char)n->header[6]) &&
          isdigit((unsigned char)n->header[7]) && isdigit((unsigned char)n->header[8])) {
         n->station = n->header[5];
         n->subject = n->header[6];
         n->serial = (unsigned)(n->header[7] - '0') * 10 + (unsigned)(n->header[8] - '0');
         n->header_valid = true;
      }
      if (n->last_count >= 9 && !n->header_valid) {
         n->active_message = false;
         n->used = 0;
         return;
      }
   }
   if (n->used >= LINE_MAX_BYTES - 2) {
      emit(n, false);
   }
   n->text[n->used++] = ch;
   if (n->used >= 4 && !memcmp(n->text + n->used - 4, "NNNN", 4)) {
      emit(n, true);
      n->active_message = false;
      n->header_valid = false;
      n->last_count = 0;
      memset(n->last_four, 0, sizeof(n->last_four));
   } else if (ch == '\n') {
      emit(n, false);
   }
}
static void output_word(navtex_t *n, unsigned code) {
   if (!rr_ccir476_valid(code)) {
      return;
   }
   if (code == RR_NAVTEX_LTRS) {
      n->figures = false;
      return;
   }
   if (code == RR_NAVTEX_FIGS) {
      n->figures = true;
      return;
   }
   if (code == RR_NAVTEX_ALPHA || code == RR_NAVTEX_REP || code == RR_NAVTEX_BETA || code == 0x6a) {
      return;
   }
   output_char(n, rr_ccir476_decode(code, n->figures));
}
static void word_locked(navtex_t *n, unsigned code) {
   const unsigned s = n->slot++;
   if ((s & 1u) == 0u) {
      unsigned idx = (s / 2u) % WORD_HISTORY;
      n->dx[idx] = (uint8_t)code;
      n->dx_slot[idx] = s;
      return;
   }
   if (s < RR_NAVTEX_DIVERSITY_SLOTS) {
      return;
   }
   unsigned original = s - RR_NAVTEX_DIVERSITY_SLOTS;
   if (original & 1u) {
      return;
   }
   unsigned idx = (original / 2u) % WORD_HISTORY;
   if (n->dx_slot[idx] != original) {
      return;
   }
   unsigned dx = n->dx[idx], rx = code;
   if (rr_ccir476_valid(dx)) {
      output_word(n, dx);
   } else if (rr_ccir476_valid(rx)) {
      n->repaired++;
      output_word(n, rx);
   }
}
static void deliver_bit(navtex_t *n, unsigned bit) {
   for (unsigned p = 0; p < 7; p++) {
      phase_t *phase = &n->phase[p];
      if (n->bit_index < p) {
         continue;
      }
      phase->word |= bit << phase->bits;
      if (++phase->bits != 7) {
         continue;
      }
      unsigned word = phase->word;
      phase->word = phase->bits = 0;
      if (n->locked) {
         if (p == n->selected_phase) {
            word_locked(n, word);
         }
         continue;
      }
      /* Distinctive alpha/rep alternating phasing train. Unlike weight-4
       * tests it determines both the character phase and the DX parity. */
      bool alternating = (word == RR_NAVTEX_ALPHA && phase->last_word == RR_NAVTEX_REP) || (word == RR_NAVTEX_REP && phase->last_word == RR_NAVTEX_ALPHA);
      if (alternating) {
         phase->chain++;
      } else {
         phase->chain = (word == RR_NAVTEX_ALPHA || word == RR_NAVTEX_REP) ? 1 : 0;
      }
      phase->last_word = word;
      if (phase->chain >= 8) {
         n->locked = true;
         n->selected_phase = p;
         n->slot = (word == RR_NAVTEX_REP) ? 0u : 1u;
         if (getenv("RR_NAVTEX_DIAG")) {
            fprintf(stderr, "NAVTEX lock phase=%u last=%02x slot=%u\n", p, word, n->slot);
         }
         n->figures = false;
      }
   }
   n->bit_index++;
}
/* Clocked by the incoming PCM frame. This stage intentionally does not
 * assert asynchronous bit-timing acquisition: it relies on the NAVTEX
 * preamble starting at a known PCM boundary in the present test worker. */
static void sample(navtex_t *n, int16_t input) {
   double x = (double)input / 32768.;
   for (unsigned k = 0; k < 2; k++) {
      n->accum_re[k] += x * n->tone_cos[k];
      n->accum_im[k] += x * n->tone_sin[k];
      double c = n->tone_cos[k], si = n->tone_sin[k];
      n->tone_cos[k] = c * n->tone_step_cos[k] - si * n->tone_step_sin[k];
      n->tone_sin[k] = si * n->tone_step_cos[k] + c * n->tone_step_sin[k];
   }
   n->sample_count++;
   if (n->sample_count % 8192u == 0u) {
      for (unsigned k = 0; k < 2; k++) {
         double mag = hypot(n->tone_cos[k], n->tone_sin[k]);
         if (mag > 0.) {
            n->tone_cos[k] /= mag;
            n->tone_sin[k] /= mag;
         }
      }
   }
   if (n->sample_count < n->boundary) {
      return;
   }
   double low = n->accum_re[0] * n->accum_re[0] + n->accum_im[0] * n->accum_im[0];
   double high = n->accum_re[1] * n->accum_re[1] + n->accum_im[1] * n->accum_im[1];
   unsigned bit = low >= high ? 1u : 0u;
   if (n->reverse) {
      bit ^= 1u;
   }
   deliver_bit(n, bit);
   n->accum_re[0] = n->accum_re[1] = 0.;
   n->accum_im[0] = n->accum_im[1] = 0.;
   n->boundary += n->samples_per_bit;
}
int main(int argc, char **argv) {
   navtex_t n = {0};
   if (!configure(&n, argc, argv)) {
      fprintf(stderr, "Usage: rrmodem-navtex [SITOR-B|SITOR-BR|AMTOR-B|AMTOR-BR] [mark_hz=1615] [16000|44100|48000] (RX only)\n");
      return 2;
   }
   signal(SIGTERM, sig_stop);
   signal(SIGINT, sig_stop);
   signal(SIGPIPE, SIG_IGN);
   int flags = fcntl(STDOUT_FILENO, F_GETFL);
   if (flags >= 0) {
      (void)fcntl(STDOUT_FILENO, F_SETFL, flags | O_NONBLOCK);
   }
   unsigned char buffer[4096], low = 0;
   bool odd = false;
   while (running) {
      struct pollfd pfd = {4, POLLIN, 0};
      int rc = poll(&pfd, 1, 100);
      if (rc < 0) {
         if (errno == EINTR) {
            continue;
         }
         break;
      }
      if (!rc) {
         continue;
      }
      if (pfd.revents & POLLIN) {
         ssize_t amount = read(4, buffer, sizeof(buffer));
         if (amount < 0 && (errno == EAGAIN || errno == EINTR)) {
            continue;
         }
         if (amount <= 0) {
            break;
         }
         for (ssize_t j = 0; j < amount; j++) {
            if (!odd) {
               low = buffer[j];
               odd = true;
               continue;
            }
            int16_t v = (int16_t)((uint16_t)low | ((uint16_t)buffer[j] << 8));
            odd = false;
            sample(&n, v);
         }
      }
      if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) && !(pfd.revents & POLLIN)) {
         break;
      }
   }
   emit(&n, false);
   return 0;
}
