// SPDX-License-Identifier: GPL-2.0-only
/* Receive-only Feld Hellschreiber. FD4 mono S16LE: 16/44.1/48 kHz.
 * FD1 bounded HELL_BEGIN / HELL_COLUMN / HELL_END raster events.
 * Feld Hell uses a 122.5 baud OOK tone, seven rows per column, scanned
 * bottom-to-top, 17.5 columns/second. There is no on-air text encoding,
 * no OCR and no transmit/PTT interface.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "hell-protocol.h"

#define PI 3.14159265358979323846
#define HELL_BAUD RR_HELL_BAUD
#define HELL_WIDTH RR_HELL_PAGE_COLUMNS
#define HELL_HEIGHT RR_HELL_PRINT_ROWS
#define HELL_ROWS RR_HELL_ROWS

static volatile sig_atomic_t running = 1;
static void signal_stop(int sig) {
   (void)sig;
   running = 0;
}

/* Image events are individually bounded, single-write records. Never
 * allow the decoder process to stall FD4 because an idle UI has stopped
 * reading FD1. A full event buffer drops a column instead of blocking.
 * Caller-visible payloads are at most 80 bytes and newline terminated. */
static void emit_line(const char *fmt, ...) {
   char line[112];
   va_list ap;
   va_start(ap, fmt);
   int n = vsnprintf(line, sizeof(line), fmt, ap);
   va_end(ap);
   if (n <= 0 || (size_t)n >= sizeof(line)) {
      return;
   }
   ssize_t sent = write(STDOUT_FILENO, line, (size_t)n);
   if (sent >= 0 && sent < n) {
      if (write(STDOUT_FILENO, "\n", 1) < 0) { /* drop */
      }
   }
}

typedef struct {
   unsigned rate, center;
   double phasor_r, phasor_i, osc_r, osc_i;
   double filtered_r, filtered_i, alpha, peak, phase, symbol_on;
   unsigned symbol_frames;
   unsigned char column[HELL_ROWS];
   unsigned bit, position, quiet;
   unsigned long page;
   bool active;
} hell_t;

static bool decimal_arg(const char *s, unsigned *out) {
   if (!s || !*s) {
      return false;
   }
   char *end = NULL;
   errno = 0;
   unsigned long n = strtoul(s, &end, 10);
   if (errno || end == s || *end || n > 1000000) {
      return false;
   }
   *out = (unsigned)n;
   return true;
}
static bool configure(hell_t *h, int argc, char **argv) {
   if (argc > 3) {
      return false;
   }
   h->rate = 16000;
   h->center = RR_HELL_DEFAULT_AUDIO_HZ;
   if (argc >= 2 && (!decimal_arg(argv[1], &h->center) || h->center < 300 || h->center > 5000)) {
      return false;
   }
   if (argc == 3 && (!decimal_arg(argv[2], &h->rate) || (h->rate != 16000 && h->rate != 44100 && h->rate != 48000))) {
      return false;
   }
   if (h->center + 600 >= h->rate / 2) {
      return false;
   }
   const double w = 2. * PI * h->center / h->rate;
   h->osc_r = cos(w);
   h->osc_i = sin(w);
   h->phasor_r = 1.;
   /* A ~2ms coherent envelope LPF rejects adjacent audio energy yet
    * resolves the nominal 8.16ms on/off mark element. */
   h->alpha = 1. - exp(-1. / (.002 * h->rate));
   return true;
}
static void announce(hell_t *h) {
   h->active = true;
   h->bit = 0;
   h->position = 0;
   h->quiet = 0;
   h->page++;
   emit_line("HELL_BEGIN %lu %u %u %u\n", h->page, HELL_WIDTH, HELL_HEIGHT, h->center);
}
static void finish(hell_t *h) {
   if (h->active) {
      emit_line("HELL_END %lu\n", h->page);
   }
   h->active = false;
   h->bit = 0;
   h->position = 0;
}
static void column(hell_t *h) {
   static const char hex[] = "0123456789abcdef";
   char pixels[HELL_HEIGHT * 2 + 1];
   /* Each scanned 7-row column is printed twice vertically. A shift in
    * sampling phase is harmless to a human-readable Hell raster. */
   for (unsigned i = 0; i < HELL_ROWS; i++) {
      /* Scan arrives bottom-to-top; GTK raster indexes top-to-bottom. */
      const unsigned char c = h->column[rr_hell_scan_row(i)] ? 0 : 255;
      for (unsigned j = 0; j < 2; j++) {
         unsigned row = i * 2 + j;
         pixels[2 * row] = hex[c >> 4];
         pixels[2 * row + 1] = hex[c & 15];
      }
   }
   pixels[HELL_HEIGHT * 2] = 0;
   emit_line("HELL_COLUMN %lu %u %s\n", h->page, h->position, pixels);
   if (++h->position == HELL_WIDTH) {
      finish(h);
      announce(h);
   }
}
static void symbol(hell_t *h, bool on) {
   if (!h->active) {
      if (!on) {
         return;
      }
      announce(h);
   }
   h->column[h->bit++] = on ? 1 : 0;
   h->quiet = on ? 0 : h->quiet + 1;
   if (h->bit == HELL_ROWS) {
      column(h);
      h->bit = 0;
   }
   /* One short blank tail completes a printed word, but an idle audio
    * input never creates endless blank images. */
   if (h->quiet > 245) {
      finish(h);
   }
}
static void sample(hell_t *h, int16_t input) {
   const double x = (double)input / 32768.;
   h->filtered_r += h->alpha * (x * h->phasor_r - h->filtered_r);
   h->filtered_i += h->alpha * (x * h->phasor_i - h->filtered_i);
   double r = h->phasor_r, i = h->phasor_i;
   h->phasor_r = r * h->osc_r - i * h->osc_i;
   h->phasor_i = i * h->osc_r + r * h->osc_i;
   if (++h->symbol_frames == 4096) {
      double norm = hypot(h->phasor_r, h->phasor_i);
      if (norm > 0) {
         h->phasor_r /= norm;
         h->phasor_i /= norm;
      }
      h->symbol_frames = 0;
   }
   double power = h->filtered_r * h->filtered_r + h->filtered_i * h->filtered_i;
   double decay = 1. - 1. / (h->rate * .8);
   h->peak = fmax(power, h->peak * decay);
   /* Minimum gate rejects silent hardware noise. Relative threshold
    * adapts to voice-level vs fullscale audio, without fixed gain. */
   bool keyed = power > fmax(.000025, h->peak * .20);
   h->symbol_on += keyed ? 1. : 0.;
   h->phase += HELL_BAUD / h->rate;
   if (h->phase >= 1.) {
      bool on = h->symbol_on >= (h->phase * h->rate / HELL_BAUD) * .52;
      symbol(h, on);
      h->phase -= 1.;
      h->symbol_on = 0.;
   }
}
int main(int argc, char **argv) {
   hell_t h = {0};
   if (!configure(&h, argc, argv)) {
      fprintf(stderr, "Usage: rrmodem-hell [audio_center_hz=980] [16000|44100|48000] (RX only)\n");
      return 2;
   }
   signal(SIGINT, signal_stop);
   signal(SIGTERM, signal_stop);
   signal(SIGPIPE, SIG_IGN);
   int flags = fcntl(STDOUT_FILENO, F_GETFL);
   if (flags >= 0) {
      (void)fcntl(STDOUT_FILENO, F_SETFL, flags | O_NONBLOCK);
   }
   uint8_t buffer[4096], low = 0;
   bool odd = false;
   while (running) {
      struct pollfd p = {.fd = 4, .events = POLLIN};
      int result = poll(&p, 1, 100);
      if (result < 0) {
         if (errno == EINTR) {
            continue;
         }
         break;
      }
      if (!result) {
         continue;
      }
      if (p.revents & POLLIN) {
         ssize_t got = read(4, buffer, sizeof(buffer));
         if (got < 0 && (errno == EINTR || errno == EAGAIN)) {
            continue;
         }
         if (got <= 0) {
            break;
         }
         for (ssize_t j = 0; j < got; j++) {
            if (!odd) {
               low = buffer[j];
               odd = true;
               continue;
            }
            int16_t v = (int16_t)((uint16_t)low | ((uint16_t)buffer[j] << 8));
            odd = false;
            sample(&h, v);
         }
      }
      if ((p.revents & (POLLHUP | POLLERR | POLLNVAL)) && !(p.revents & POLLIN)) {
         break;
      }
   }
   finish(&h);
   return 0;
}
