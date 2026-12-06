// SPDX-License-Identifier: GPL-2.0-only
/* Native MFSK16/32/64 text RX with preamble-assisted carrier and clock lock.
 * FD4: 16/44.1/48k mono S16LE; FD1: bounded mfsk.decode JSON.
 * 16 Goertzel channels, bounded AFC, adaptive symbol clock, Gray decode,
 * NASA K7 rate-1/2 Viterbi (hard decisions), MFSK Varicode.
 * RX only: does not open an audio device, FD5, rig control or PTT.
 *
 * Preamble-assisted burst acquisition uses MFSK16's known zero-symbol
 * idle/preamble tone. This is not yet a validated over-the-air demodulator:
 * non-preamble mid-stream attach, fades and multipath still need testing.
 */
#define _POSIX_C_SOURCE 200809L
#include "mfsk16-protocol.h"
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
#define TRACE_BITS 48u
#define MAX_TEXT 176u
#define PUNCTURE 2u
#define UNREACHABLE 1000000
/* Fixed size buffers at <=48 kHz: at most 6 x 3072 startup frames,
 * 2+ symbols of ring history; no unbounded receive allocations. */
#define ACQUIRE_MAX 20480u
#define HISTORY_SIZE 8192u
#define AFC_LIMIT_HZ 60.0
#define MIN_CARRIER_POWER 0.000012

static volatile sig_atomic_t active = 1;
static void stop_signal(int sig) {
   (void)sig;
   active = 0;
}

typedef struct {
   uint8_t cells[RR_MFSK16_INTERLEAVE_DEPTH][4][4];
} deinterleaver_t;
typedef struct {
   int score[64];
   uint64_t paths[64];
   unsigned steps;
} viterbi_t;
typedef struct {
   unsigned sample_rate, center, mode_baud;
   bool reverse, locked;
   double afc_hz, timing_velocity, last_clock_adjust;
   uint64_t sample_number;
   double boundary, step_samples;
   int16_t samples[HISTORY_SIZE];
   int16_t preamble[ACQUIRE_MAX];
   unsigned preamble_count, preamble_target;
   unsigned quiet_symbols;
   deinterleaver_t interleave;
   viterbi_t fec;
   uint8_t pair[2];
   unsigned pair_used;
   uint32_t datashreg;
   char text[MAX_TEXT];
   size_t text_used;
   uint64_t last_output_sample;
} mfsk_t;

static bool number(const char *s, unsigned *result) {
   if (!s || !*s) {
      return false;
   }
   char *end = NULL;
   errno = 0;
   unsigned long v = strtoul(s, &end, 10);
   if (errno || end == s || *end || v > 1000000) {
      return false;
   }
   *result = (unsigned)v;
   return true;
}
static bool setup(mfsk_t *m, int argc, char **argv) {
   if (argc < 1 || argc > 4) {
      return false;
   }
   const char *mode = argc >= 2 ? argv[1] : "MFSK16";
   if (!strcmp(mode, "MFSK16") || !strcmp(mode, "MFSK16R")) {
      m->mode_baud = 16;
   } else if (!strcmp(mode, "MFSK32") || !strcmp(mode, "MFSK32R")) {
      m->mode_baud = 32;
   } else if (!strcmp(mode, "MFSK64") || !strcmp(mode, "MFSK64R")) {
      m->mode_baud = 64;
   } else {
      return false;
   }
   m->reverse = (mode[strlen(mode) - 1] == 'R');
   m->center = RR_MFSK16_CENTER_HZ;
   m->sample_rate = 16000;
   if (argc >= 3 && (!number(argv[2], &m->center) || m->center < 350 || m->center > 5000)) {
      return false;
   }
   if (argc == 4 && (!number(argv[3], &m->sample_rate) || (m->sample_rate != 16000 && m->sample_rate != 44100 && m->sample_rate != 48000))) {
      return false;
   }
   /* All sixteen bins must fit the actual rate and within Nyquist. */
   double halfspan = 7.5 * m->mode_baud * 0.9765625;
   if (m->center - halfspan < 180. || m->center + halfspan + 180. >= m->sample_rate / 2) {
      return false;
   }
   m->step_samples = m->sample_rate / (m->mode_baud * 0.9765625);
   m->boundary = m->step_samples;
   m->preamble_target = (unsigned)ceil(m->step_samples * 6.);
   if (m->preamble_target > ACQUIRE_MAX) {
      return false;
   }
   for (unsigned k = 0; k < RR_MFSK16_INTERLEAVE_DEPTH; k++) {
      for (unsigned i = 0; i < 4; i++) {
         for (unsigned j = 0; j < 4; j++) {
            m->interleave.cells[k][i][j] = PUNCTURE;
         }
      }
   }
   for (unsigned state = 0; state < 64; state++) {
      m->fec.score[state] = state ? UNREACHABLE : 0;
   }
   m->datashreg = 1;
   return true;
}
static void flush_text(mfsk_t *m) {
   if (!m->text_used) {
      return;
   }
   char escaped[MAX_TEXT * 2 + 1];
   unsigned p = 0;
   for (size_t i = 0; i < m->text_used; i++) {
      unsigned char ch = (unsigned char)m->text[i];
      if (ch == '"' || ch == '\\') {
         escaped[p++] = '\\';
      }
      if (ch >= 32 && ch < 127) {
         escaped[p++] = (char)ch;
      }
   }
   escaped[p] = 0;
   char line[512];
   int n = snprintf(line, sizeof(line),
                    "{\"type\":\"mfsk.decode\",\"mode\":\"MFSK%u\","
                    "\"center_hz\":%u,\"afc_hz\":%.2f,"
                    "\"tuned_center_hz\":%.2f,\"timing_adjust_samples\":%.2f,"
                    "\"locked\":%s,\"reverse\":%s,\"text\":\"%s\"}\n",
                    m->mode_baud, m->center, m->afc_hz, m->center + m->afc_hz, m->last_clock_adjust, m->locked ? "true" : "false",
                    m->reverse ? "true" : "false", escaped);
   if (n > 0 && (size_t)n < sizeof(line)) {
      ssize_t written = write(STDOUT_FILENO, line, (size_t)n);
      if (written < 0) { /* nonblocking FD1 may drop one record */
      }
   }
   m->text_used = 0;
}
static void text_char(mfsk_t *m, int ch) {
   if (ch == '\n' || ch == '\r') {
      flush_text(m);
      return;
   }
   if (ch < 32 || ch >= 127) {
      return;
   }
   if (m->text_used + 1 >= MAX_TEXT) {
      flush_text(m);
   }
   m->text[m->text_used++] = (char)ch;
   m->last_output_sample = m->sample_number;
}
/* Varicode codewords include two trailing zeros. The NEXT leading one
 * completes the delimiter 001 and consumes the existing codeword. */
static void recovered_bit(mfsk_t *m, unsigned bit) {
   m->datashreg = ((m->datashreg << 1) | (bit & 1u)) & 0x1ffffu;
   if ((m->datashreg & 7u) == 1u) {
      unsigned code = m->datashreg >> 1;
      text_char(m, rr_mfsk_varidec(code));
      m->datashreg = 1;
   }
}
/* Viterbi hard-decision survivor history. 64 states for K=7, with
 * 48-bit traceback. Best-state old bit is emitted once per coded pair.
 * Metrics are renormalized every step to avoid overflow. */
static void fec_pair(mfsk_t *m, unsigned b0, unsigned b1) {
   viterbi_t *v = &m->fec;
   int next[64];
   uint64_t paths[64];
   for (unsigned i = 0; i < 64; i++) {
      next[i] = UNREACHABLE;
      paths[i] = 0;
   }
   for (unsigned prev = 0; prev < 64; prev++) {
      if (v->score[prev] >= UNREACHABLE) {
         continue;
      }
      for (unsigned bit = 0; bit < 2; bit++) {
         unsigned reg = ((prev << 1) | bit) & 127u;
         unsigned state = reg & 63u;
         unsigned e0 = rr_mfsk_parity(reg & RR_MFSK16_POLY1);
         unsigned e1 = rr_mfsk_parity(reg & RR_MFSK16_POLY2);
         int score = v->score[prev] + (e0 != b0) + (e1 != b1);
         if (score < next[state]) {
            next[state] = score;
            paths[state] = (v->paths[prev] << 1) | bit;
         }
      }
   }
   int minimum = UNREACHABLE;
   unsigned best = 0;
   for (unsigned st = 0; st < 64; st++) {
      if (next[st] < minimum) {
         minimum = next[st];
         best = st;
      }
   }
   for (unsigned st = 0; st < 64; st++) {
      v->score[st] = next[st] >= UNREACHABLE ? UNREACHABLE : next[st] - minimum;
      v->paths[st] = paths[st];
   }
   v->steps++;
   if (v->steps >= TRACE_BITS) {
      recovered_bit(m, (unsigned)((v->paths[best] >> (TRACE_BITS - 1u)) & 1u));
   }
}
/* Reverse 4x4x10 diagonal interleaver; 2 means a startup puncture.
 * The bit ordering is MSB first for each Gray-decoded four-bit symbol. */
static void symbol_bits(mfsk_t *m, unsigned gray_tone) {
   unsigned binary = rr_mfsk_gray_decode(gray_tone);
   uint8_t bits[4];
   for (unsigned i = 0; i < 4; i++) {
      bits[i] = (uint8_t)((binary >> (3u - i)) & 1u);
   }
   for (unsigned k = 0; k < RR_MFSK16_INTERLEAVE_DEPTH; k++) {
      for (unsigned i = 0; i < 4; i++) {
         uint8_t *line = m->interleave.cells[k][i];
         for (unsigned j = 0; j < 3; j++) {
            line[j] = line[j + 1];
         }
         line[3] = bits[i];
      }
      for (unsigned i = 0; i < 4; i++) {
         bits[i] = m->interleave.cells[k][i][i];
      }
   }
   for (unsigned i = 0; i < 4; i++) {
      m->pair[m->pair_used++] = bits[i];
      if (m->pair_used == 2) {
         if (m->pair[0] < 2 && m->pair[1] < 2) {
            fec_pair(m, m->pair[0], m->pair[1]);
         }
         m->pair_used = 0;
      }
   }
}
/* Normalized single-bin Goertzel power (squared sine amplitude).
 * Keeping the power scale independent of rate/window length lets the
 * acquisition and tracking threshold work at all three PCM clocks. */
static double tone_power(const int16_t *samples, unsigned len, unsigned rate, double frequency) {
   if (len < 64 || frequency < 100 || frequency >= rate / 2. - 100) {
      return 0.;
   }
   const double coefficient = 2. * cos(2. * PI * frequency / rate);
   double a = 0., b = 0.;
   for (unsigned i = 0; i < len; i++) {
      double t = (double)samples[i] / 32768. + coefficient * a - b;
      b = a;
      a = t;
   }
   double p = a * a + b * b - coefficient * a * b;
   return fmax(0., 4. * p / ((double)len * len));
}
static void reset_fec(mfsk_t *m) {
   memset(&m->interleave, PUNCTURE, sizeof(m->interleave));
   /* Startup puncture in each diagonal stage, not a binary zero. */
   for (unsigned k = 0; k < RR_MFSK16_INTERLEAVE_DEPTH; k++) {
      for (unsigned i = 0; i < 4; i++) {
         for (unsigned j = 0; j < 4; j++) {
            m->interleave.cells[k][i][j] = PUNCTURE;
         }
      }
   }
   memset(&m->fec, 0, sizeof(m->fec));
   for (unsigned st = 0; st < 64; st++) {
      m->fec.score[st] = st ? UNREACHABLE : 0;
   }
   m->pair_used = 0;
   m->datashreg = 1;
   m->quiet_symbols = 0;
}
/* Estimate the actual transmitted preamble tone before decoding. For
 * MFSK16 the FEC/interleaver zero preamble is the edge bin (0 or 15).
 * The onset detector permits arbitrary burst start sample and an idle
 * soundcard. Searching an edge tone avoids a one-bin ambiguity when the
 * center is off by more than half of a 15.625 Hz spacing. */
static bool acquire(mfsk_t *m, unsigned *onset) {
   const unsigned N = m->preamble_count;
   const unsigned quarter = (unsigned)(m->step_samples * 0.12);
   if (N < m->step_samples * 4 || !quarter) {
      return false;
   }
   /* Find the first sufficiently energetic chunk relative to the burst's
    * strongest observed chunk. RMS below 550 (PCM16) is not a lock. */
   double maximum = 0.;
   unsigned first = 0;
   for (unsigned j = 0; j + quarter <= N; j += quarter) {
      double e = 0.;
      for (unsigned i = j; i < j + quarter; i++) {
         double v = m->preamble[i];
         e += v * v;
      }
      e = sqrt(e / quarter);
      if (e > maximum) {
         maximum = e;
      }
   }
   if (maximum < 550.) {
      return false;
   }
   for (unsigned j = 0; j + quarter <= N; j += quarter) {
      double e = 0.;
      for (unsigned i = j; i < j + quarter; i++) {
         double v = m->preamble[i];
         e += v * v;
      }
      if (sqrt(e / quarter) > fmax(550., maximum * .25)) {
         first = j;
         break;
      }
   }
   unsigned length = (unsigned)round(m->step_samples * 2.);
   if (length < 64 || length > N) {
      return false;
   }
   const double edge = m->center + (m->reverse ? 7.5 : -7.5) * (m->mode_baud * 0.9765625);
   double best = 0.;
   int best_offset = 0;
   /* Multiple windows avoid falsely rejecting a burst that begins near
    * the end of the acquisition buffer. */
   for (unsigned j = 0; j + length <= N; j += (unsigned)m->step_samples) {
      if (j + length < first + length / 2) {
         continue;
      }
      for (int offset = -60; offset <= 60; offset += 2) {
         double score = tone_power(m->preamble + j, length, m->sample_rate, edge + offset);
         if (score > best) {
            best = score;
            best_offset = offset;
         }
      }
   }
   if (best < MIN_CARRIER_POWER * 6.) {
      return false;
   }
   m->afc_hz = best_offset;
   if (getenv("RR_MFSK_DIAG")) {
      fprintf(stderr, "MFSK%u lock onset=%u afc=%d best=%.4g\n", m->mode_baud, first, best_offset, best);
   }
   *onset = first;
   return true;
}
/* Keep the symbol history in a bounded ring. Only one contiguous symbol
 * is copied when its scheduled end is reached, so FD4 is nonblocking and
 * all 16 narrowband tones share the same sample/clock geometry. */
static void sample_locked(mfsk_t *m, int16_t pcm) {
   m->samples[m->sample_number & (HISTORY_SIZE - 1u)] = pcm;
   m->sample_number++;
   if ((double)m->sample_number >= m->boundary) {
      const unsigned count = (unsigned)round(m->step_samples);
      int16_t symbol[3072], early[1536], late[1536];
      if (count > 3072 || count < 64) {
         return;
      }
      for (unsigned j = 0; j < count; j++) {
         symbol[j] = m->samples[(m->sample_number - count + j) & (HISTORY_SIZE - 1u)];
      }
      double strongest = 0., second = 0.;
      unsigned winning = 0;
      for (unsigned i = 0; i < 16; i++) {
         double frequency = m->center + m->afc_hz + ((double)i - 7.5) * (m->mode_baud * 0.9765625);
         double p = tone_power(symbol, count, m->sample_rate, frequency);
         if (p > strongest) {
            second = strongest;
            strongest = p;
            winning = i;
         } else if (p > second) {
            second = p;
         }
      }
      double correction = 0.;
      if (strongest > MIN_CARRIER_POWER && strongest > second * 1.13) {
         double center = m->center + m->afc_hz + ((double)winning - 7.5) * (m->mode_baud * 0.9765625);
         /* Decision-directed frequency discriminator. 3-point parabola
          * around the selected 15.625-Hz tone, smoothed by a bounded loop.
          * Skipped on ambiguous/noisy symbols to avoid chasing adjacent
          * Varicode carriers. */
         if (m->mode_baud == 16 && strongest > second * 1.6) {
            double left = tone_power(symbol, count, m->sample_rate, center - 4.);
            double right = tone_power(symbol, count, m->sample_rate, center + 4.);
            double curvature = left - 2. * strongest + right;
            if (curvature < -1e-7) {
               double delta = 2. * (left - right) / curvature;
               if (isfinite(delta) && fabs(delta) < 6.) {
                  double new_afc = m->afc_hz + 0.12 * delta;
                  m->afc_hz = fmax(-AFC_LIMIT_HZ, fmin(AFC_LIMIT_HZ, new_afc));
               }
            }
         }
         /* Decision-directed early/late clock loop: compare the energy
          * of the winning carrier in the two halves of the SAME symbol.
          * A late window includes the next carrier in its late half;
          * shift the next boundary earlier. Small updates preserve FEC
          * symbol ordering and track small soundcard clock differences. */
         unsigned half = count / 2;
         for (unsigned j = 0; j < half; j++) {
            early[j] = symbol[j];
            late[j] = symbol[count - half + j];
         }
         double e = tone_power(early, half, m->sample_rate, center);
         double l = tone_power(late, half, m->sample_rate, center);
         double error = (l - e) / (e + l + 1e-8);
         /* Avoid a stationary fade/level bias becoming clock drift.
          * Bound instantaneous and integrated clock change per symbol. */
         if (m->mode_baud == 16 && fabs(error) < 0.9 && strongest > second * 1.4) {
            m->timing_velocity = fmax(-.0015 * m->step_samples, fmin(.0015 * m->step_samples, m->timing_velocity * .985 + .00035 * m->step_samples * error));
            correction = fmax(-.06 * m->step_samples, fmin(.06 * m->step_samples, .065 * m->step_samples * error + m->timing_velocity));
         }
         if (getenv("RR_MFSK_DIAG") && m->sample_number < 50 * m->step_samples) {
            fprintf(stderr, "tone s=%llu idx=%u afc=%.2f rank=%.3g/%.3g\n", (unsigned long long)(m->sample_number / m->step_samples), winning, m->afc_hz,
                    strongest, second);
         }
         symbol_bits(m, m->reverse ? (15u - winning) : winning);
         m->quiet_symbols = 0;
      } else {
         if (++m->quiet_symbols > 10) {
            /* Burst ended: reacquire the next preamble. Do not carry
             * interleaver/FEC history from an unrelated transmission. */
            flush_text(m);
            m->locked = false;
            m->preamble_count = 0;
            m->sample_number = 0;
            m->timing_velocity = 0.;
            reset_fec(m);
            return;
         }
      }
      m->last_clock_adjust = correction;
      m->boundary += m->step_samples + correction;
   }
   if (m->text_used && m->sample_number - m->last_output_sample > m->sample_rate * 1.0) {
      flush_text(m);
   }
}
static void sample(mfsk_t *m, int16_t pcm) {
   if (m->locked) {
      sample_locked(m, pcm);
      return;
   }
   if (m->preamble_count >= ACQUIRE_MAX) {
      return;
   }
   m->preamble[m->preamble_count++] = pcm;
   if (m->preamble_count < m->preamble_target) {
      return;
   }
   unsigned onset = 0;
   if (acquire(m, &onset)) {
      /* Replaying the buffered burst retains its first FEC bits.
       * If the burst began inside a soundcard frame, the energy-based
       * onset positions our first timing boundary accordingly. */
      m->locked = true;
      m->sample_number = 0;
      m->boundary = onset + m->step_samples;
      m->timing_velocity = 0.;
      reset_fec(m);
      unsigned buffered = m->preamble_count;
      for (unsigned j = 0; j < buffered; j++) {
         sample_locked(m, m->preamble[j]);
      }
      m->preamble_count = 0;
   } else {
      /* Wait for the next preamble without accumulating unlimited silence.
       * Retain one symbol to recognize a burst spanning buffer windows. */
      const unsigned keep = (unsigned)m->step_samples;
      memmove(m->preamble, m->preamble + m->preamble_count - keep, keep * sizeof(m->preamble[0]));
      m->preamble_count = keep;
   }
}
int main(int argc, char **argv) {
   mfsk_t m = {0};
   if (!setup(&m, argc, argv)) {
      fprintf(stderr, "Usage: rrmodem-mfsk [MFSK16|MFSK16R|MFSK32|MFSK32R|MFSK64|MFSK64R] [center_hz=1500] [16000|44100|48000] (RX only)\n");
      return 2;
   }
   signal(SIGTERM, stop_signal);
   signal(SIGINT, stop_signal);
   signal(SIGPIPE, SIG_IGN);
   int flags = fcntl(STDOUT_FILENO, F_GETFL);
   if (flags >= 0) {
      (void)fcntl(STDOUT_FILENO, F_SETFL, flags | O_NONBLOCK);
   }
   uint8_t buf[4096], low = 0;
   bool odd = false;
   while (active) {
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
         ssize_t count = read(4, buf, sizeof(buf));
         if (count < 0 && (errno == EINTR || errno == EAGAIN)) {
            continue;
         }
         if (count <= 0) {
            break;
         }
         for (ssize_t i = 0; i < count; i++) {
            if (!odd) {
               low = buf[i];
               odd = true;
               continue;
            }
            int16_t pcm = (int16_t)((uint16_t)low | ((uint16_t)buf[i] << 8));
            odd = false;
            sample(&m, pcm);
         }
      }
      if ((p.revents & (POLLERR | POLLHUP | POLLNVAL)) && !(p.revents & POLLIN)) {
         break;
      }
   }
   flush_text(&m);
   return 0;
}
