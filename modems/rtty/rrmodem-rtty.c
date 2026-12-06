// SPDX-License-Identifier: GPL-2.0-only
/* Receive-only RTTY/ITA2 Baudot decoder. FD4: mono S16LE 16/44.1/48k PCM.
 * FD1: newline-delimited JSON decode records. No TX, PTT, or rig access.
 * Default: 45.45 baud, 170 Hz shift, 2125 Hz mark, 2295 Hz space.
 * Usage: rrmodem-rtty [45|50|75|100][-425|-850][R][A] [mark Hz] [PCM rate]
 * Suffix A: bounded initial carrier acquisition (+/-75 Hz), RX-only.
 */
#define _POSIX_C_SOURCE 200809L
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
#include "ita2.h"

#define PI 3.14159265358979323846
#define OUT_TEXT 192

static volatile sig_atomic_t running = 1;
static void on_signal(int signum) {
   (void)signum;
   running = 0;
}

typedef enum { SEARCH_START, CHECK_START, DATA_BITS, CHECK_STOP } phase_t;
typedef struct {
   unsigned sample_rate, mark_hz, shift_hz;
   double baud, samples_per_bit, alpha;
   bool reverse, figures_mode, auto_tune;
   int afc_hz;
   double mix[2][4];        /* I, Q, cos(phase), sin(phase) */
   double oscillator[2][2]; /* cos(dphase), sin(dphase) */
   double level[2];
   int tone, last_tone;
   unsigned mark_run;
   uint64_t samples;
   phase_t phase;
   double next_sample;
   unsigned bit_index, word;
   char text[OUT_TEXT];
   size_t text_len;
   uint64_t last_char_sample;
} rtty_t;

static bool parse_mode(const char *s, double *baud, unsigned *shift, bool *reverse, bool *auto_tune) {
   if (!s) {
      return false;
   }
   unsigned n = 0;
   if (!strncmp(s, "45", 2)) {
      *baud = 45.45454545454545;
      n = 2;
   } else if (!strncmp(s, "50", 2)) {
      *baud = 50.;
      n = 2;
   } else if (!strncmp(s, "75", 2)) {
      *baud = 75.;
      n = 2;
   } else if (!strncmp(s, "100", 3)) {
      *baud = 100.;
      n = 3;
   } else {
      return false;
   }
   *shift = 170;
   if (!strncmp(s + n, "-425", 4)) {
      *shift = 425;
      n += 4;
   } else if (!strncmp(s + n, "-850", 4)) {
      *shift = 850;
      n += 4;
   }
   *reverse = s[n] == 'R';
   if (*reverse) {
      n++;
   }
   *auto_tune = s[n] == 'A';
   if (*auto_tune) {
      n++;
   }
   return s[n] == '\0';
}
static bool rate_arg(const char *s, unsigned *rate) {
   if (!strcmp(s, "16000")) {
      *rate = 16000;
      return true;
   }
   if (!strcmp(s, "44100")) {
      *rate = 44100;
      return true;
   }
   if (!strcmp(s, "48000")) {
      *rate = 48000;
      return true;
   }
   return false;
}
static bool mark_arg(const char *s, unsigned shift, unsigned *mark) {
   if (!s || !*s) {
      return false;
   }
   char *end = NULL;
   errno = 0;
   unsigned long value = strtoul(s, &end, 10);
   if (errno || end == s || *end || value < 300 || value > 5000 || value + shift >= 7500) {
      return false;
   }
   *mark = (unsigned)value;
   return true;
}
static bool configure(rtty_t *r, int argc, char **argv) {
   if (argc < 1 || argc > 4) {
      return false;
   }
   const char *mode = argc >= 2 ? argv[1] : "45";
   if (!parse_mode(mode, &r->baud, &r->shift_hz, &r->reverse, &r->auto_tune)) {
      return false;
   }
   r->mark_hz = 2125;
   r->sample_rate = 16000;
   if (argc >= 3 && !mark_arg(argv[2], r->shift_hz, &r->mark_hz)) {
      return false;
   }
   if (argc >= 4 && !rate_arg(argv[3], &r->sample_rate)) {
      return false;
   }
   if (r->mark_hz + r->shift_hz >= r->sample_rate / 2 - 200) {
      return false;
   }
   r->samples_per_bit = (double)r->sample_rate / r->baud;
   /* Narrow LPF isolates two coherent AFSK carriers. Acquisition adapts
    * to faster baud rates without the 16k legacy PCM conversion path. */
   const double tau = fmin(0.0040, 0.19 / r->baud);
   r->alpha = 1. - exp(-1. / (tau * r->sample_rate));
   double frequencies[2] = {(double)r->mark_hz, (double)(r->mark_hz + r->shift_hz)};
   for (unsigned k = 0; k < 2; k++) {
      double angle = 2. * PI * frequencies[k] / r->sample_rate;
      r->mix[k][2] = 1.;
      r->mix[k][3] = 0.;
      r->oscillator[k][0] = cos(angle);
      r->oscillator[k][1] = sin(angle);
   }
   return true;
}
/* One-time receive frequency acquisition. The first 0.5 second of
 * the stream is buffered and replayed; timekeeping/framing still sees all
 * samples. Coherent energy is measured independently for the nominal MARK
 * and SPACE carriers over a bounded +/-75 Hz search, with a Hann window.
 * The two-tone sum tolerates acquisition in the middle of an ITA2 frame,
 * rather than assuming the stream begins on an idle MARK.
 *
 * This intentionally does not reconfigure a running decoder from arbitrary
 * noise. It is a one-time acquisition, not continuous drift tracking/AFC.
 */
#define ACQUIRE_MAX 24000
static void tune_oscillators(rtty_t *r, int correction) {
   r->afc_hz = correction;
   for (unsigned k = 0; k < 2; k++) {
      double hz = (double)r->mark_hz + k * r->shift_hz + correction;
      double step = 2. * PI * hz / r->sample_rate;
      r->oscillator[k][0] = cos(step);
      r->oscillator[k][1] = sin(step);
      r->mix[k][0] = r->mix[k][1] = 0.;
      r->mix[k][2] = 1.;
      r->mix[k][3] = 0.;
   }
}
static double coherent_power(const int16_t *pcm, size_t count, unsigned rate, double hz) {
   double step = 2. * PI * hz / rate, c = 1., si = 0., dc = cos(step), ds = sin(step);
   double re = 0., im = 0.;
   for (size_t i = 0; i < count; i++) {
      double window = 0.5 - 0.5 * cos(2. * PI * i / (count - 1));
      double sample = window * pcm[i] / 32768.;
      re += sample * c;
      im += sample * si;
      double next_c = c * dc - si * ds;
      si = si * dc + c * ds;
      c = next_c;
      if ((i & 1023u) == 1023u) {
         double norm = hypot(c, si);
         if (norm > 0) {
            c /= norm;
            si /= norm;
         }
      }
   }
   return re * re + im * im;
}
static int acquire_correction(rtty_t *r, const int16_t *pcm, size_t n) {
   if (n < r->sample_rate / 5) {
      return 0;
   }
   double rms = 0.;
   for (size_t i = 0; i < n; i++) {
      rms += (double)pcm[i] * pcm[i];
   }
   if (rms / n < 100. * 100.) {
      return 0; /* reject silent/noise-only streams */
   }
   double best = -1.;
   int result = 0;
   for (int offset = -75; offset <= 75; offset += 5) {
      double low = (double)r->mark_hz + offset;
      double high = low + r->shift_hz;
      if (low < 200 || high >= r->sample_rate / 2. - 200) {
         continue;
      }
      double score = coherent_power(pcm, n, r->sample_rate, low) + coherent_power(pcm, n, r->sample_rate, high);
      if (score > best) {
         best = score;
         result = offset;
      }
   }
   return result;
}

static void emit_text(rtty_t *r) {
   if (!r->text_len) {
      return;
   }
   char escaped[OUT_TEXT * 2 + 4];
   size_t j = 0;
   for (size_t i = 0; i < r->text_len && j + 3 < sizeof(escaped); i++) {
      unsigned char c = (unsigned char)r->text[i];
      if (c == '\\' || c == '"') {
         escaped[j++] = '\\';
      }
      if (c >= 32 && c < 127) {
         escaped[j++] = (char)c;
      }
   }
   escaped[j] = 0;
   char line[640];
   int n =
      snprintf(line, sizeof(line),
               "{\"type\":\"rtty.decode\",\"mode\":\"RTTY%.2f\",\"baud\":%.5f,"
               "\"shift_hz\":%u,\"mark_hz\":%u,\"tune_hz\":%d,"
               "\"auto_tune\":%s,\"reverse\":%s,\"text\":\"%s\"}\n",
               r->baud, r->baud, r->shift_hz, (int)r->mark_hz + r->afc_hz, r->afc_hz, r->auto_tune ? "true" : "false", r->reverse ? "true" : "false", escaped);
   if (n > 0 && (size_t)n < sizeof(line)) {
      /* One bounded nonblocking record: a stalled UI cannot block FD4. */
      if (write(STDOUT_FILENO, line, (size_t)n) != (ssize_t)n) { /* drop */
      }
   }
   r->text_len = 0;
}
static void output_word(rtty_t *r, unsigned word) {
   if (word == RR_ITA2_LETTERS_SHIFT) {
      r->figures_mode = false;
      return;
   }
   if (word == RR_ITA2_FIGURES_SHIFT) {
      r->figures_mode = true;
      return;
   }
   char ch = rr_ita2_decode(word, r->figures_mode);
   if (ch == '\r' || ch == '\n') {
      emit_text(r);
      return;
   }
   if (!ch || (unsigned char)ch < 32) {
      return;
   }
   if (r->text_len + 1 >= sizeof(r->text)) {
      emit_text(r);
   }
   r->text[r->text_len++] = ch;
   r->last_char_sample = r->samples;
}
/* Coherent complex tone filters plus asynchronous mid-bit ITA2 sampling.
 * Detect MARK-to-SPACE start edges, confirm start and stop bit centers.
 * Inactive input cannot create valid character frames. */
static void process_sample(rtty_t *r, int16_t pcm) {
   r->samples++;
   const double x = (double)pcm / 32768.;
   for (unsigned k = 0; k < 2; k++) {
      double *m = r->mix[k];
      m[0] += r->alpha * (x * m[2] - m[0]);
      m[1] += r->alpha * (x * m[3] - m[1]);
      const double c = m[2], si = m[3];
      m[2] = c * r->oscillator[k][0] - si * r->oscillator[k][1];
      m[3] = si * r->oscillator[k][0] + c * r->oscillator[k][1];
      if ((r->samples & 4095u) == 0) {
         double norm = hypot(m[2], m[3]);
         if (norm > 0) {
            m[2] /= norm;
            m[3] /= norm;
         }
      }
      r->level[k] = m[0] * m[0] + m[1] * m[1];
   }
   double mark = r->level[r->reverse ? 1 : 0];
   double space = r->level[r->reverse ? 0 : 1];
   double total = mark + space;
   double contrast = (mark - space) / (total + 1e-12);
   int current = total < 1e-7 ? 0 : contrast > 0.17 ? 1 : contrast < -0.17 ? -1 : r->tone;
   r->tone = current;
   if (r->phase == SEARCH_START) {
      if (current == 1) {
         if (r->mark_run < (unsigned)(r->samples_per_bit * 2.)) {
            r->mark_run++;
         }
      } else if (current == -1 && r->last_tone == 1 && r->mark_run >= (unsigned)(r->samples_per_bit * 0.45)) {
         r->phase = CHECK_START;
         r->next_sample = r->samples + r->samples_per_bit * 0.5;
         r->mark_run = 0;
      } else if (current == 0) {
         r->mark_run = 0;
      } else if (current == -1) {
         r->mark_run = 0;
      }
   } else if ((double)r->samples >= r->next_sample) {
      if (r->phase == CHECK_START) {
         if (current != -1) {
            r->phase = SEARCH_START;
            r->mark_run = 0;
         } else {
            r->phase = DATA_BITS;
            r->word = 0;
            r->bit_index = 0;
            r->next_sample += r->samples_per_bit;
         }
      } else if (r->phase == DATA_BITS) {
         if (current == 0) {
            r->phase = SEARCH_START;
            r->mark_run = 0;
         } else {
            if (current == 1) {
               r->word |= 1u << r->bit_index;
            }
            if (++r->bit_index == 5) {
               r->phase = CHECK_STOP;
            }
            r->next_sample += r->samples_per_bit;
         }
      } else if (r->phase == CHECK_STOP) {
         if (current == 1) {
            output_word(r, r->word);
         }
         r->phase = SEARCH_START;
         r->mark_run = current == 1 ? (unsigned)(r->samples_per_bit * 0.5) : 0;
      }
   }
   r->last_tone = current;
   /* Publish the last partial line without waiting for another frame. */
   if (r->text_len && r->samples - r->last_char_sample > (uint64_t)(r->sample_rate * 0.65)) {
      emit_text(r);
   }
}
int main(int argc, char **argv) {
   rtty_t r = {0};
   if (!configure(&r, argc, argv)) {
      fprintf(stderr, "Usage: rrmodem-rtty [45|50|75|100][-425|-850][R][A] [mark_hz] [16000|44100|48000] (RX only)\n");
      return 2;
   }
   signal(SIGTERM, on_signal);
   signal(SIGINT, on_signal);
   signal(SIGPIPE, SIG_IGN);
   int flags = fcntl(STDOUT_FILENO, F_GETFL);
   if (flags >= 0) {
      (void)fcntl(STDOUT_FILENO, F_SETFL, flags | O_NONBLOCK);
   }
   uint8_t input[4096], low = 0;
   bool odd = false;
   int16_t acquisition[ACQUIRE_MAX];
   size_t buffered = 0;
   size_t target = r.auto_tune ? r.sample_rate / 2u : 0;
   if (target > ACQUIRE_MAX) {
      target = ACQUIRE_MAX;
   }
   while (running) {
      struct pollfd pfd = {.fd = 4, .events = POLLIN};
      int ready = poll(&pfd, 1, 100);
      if (ready < 0) {
         if (errno == EINTR) {
            continue;
         }
         break;
      }
      if (ready == 0) {
         continue;
      }
      if (pfd.revents & POLLIN) {
         ssize_t n = read(4, input, sizeof(input));
         if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
            continue;
         }
         if (n <= 0) {
            break;
         }
         for (ssize_t i = 0; i < n; i++) {
            if (!odd) {
               low = input[i];
               odd = true;
               continue;
            }
            int16_t sample = (int16_t)((uint16_t)low | ((uint16_t)input[i] << 8));
            odd = false;
            if (buffered < target) {
               acquisition[buffered++] = sample;
               if (buffered == target) {
                  tune_oscillators(&r, acquire_correction(&r, acquisition, buffered));
                  for (size_t j = 0; j < buffered; j++) {
                     process_sample(&r, acquisition[j]);
                  }
               }
            } else {
               process_sample(&r, sample);
            }
         }
      }
      if ((pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) && !(pfd.revents & POLLIN)) {
         break;
      }
   }
   if (buffered < target) {
      tune_oscillators(&r, acquire_correction(&r, acquisition, buffered));
      for (size_t j = 0; j < buffered; j++) {
         process_sample(&r, acquisition[j]);
      }
   }
   emit_text(&r);
   return 0;
}
