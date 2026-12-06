// SPDX-License-Identifier: GPL-2.0-only
/* RX-only multimon-ng adapter. FD4: 16000/44100/48000 Hz mono S16LE PCM.
 * FD1: bounded JSON decode records. FD0 commands are discarded; no TX/PTT.
 * multimon-ng reads 22050 Hz raw S16LE from a private pipe. */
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
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define MM_RATE 22050.0
#define HALF 32
#define HISTORY 128
#define QUEUE_BYTES 32768
#define MM_MAX_DEMODS 8

static volatile sig_atomic_t running = 1;
static void on_signal(int sig) {
   (void)sig;
   running = 0;
}
static int nonblock(int fd) {
   int flags = fcntl(fd, F_GETFL);
   return flags < 0 ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}
static const char *const demods[] = {"DTMF",    "EAS",    "POCSAG512", "POCSAG1200", "POCSAG2400", "FLEX",       "FLEX_NEXT", "GSC",   "UFSK1200",
                                     "CLIPFSK", "FMSFSK", "AFSK1200",  "AFSK2400",   "AFSK2400_2", "AFSK2400_3", "HAPN4800",  "ZVEI1", "ZVEI2",
                                     "ZVEI3",   "DZVEI",  "PZVEI",     "EEA",        "EIA",        "CCIR",       "MORSE_CW"};
static int selected(const char *requested, const char **out) {
   if (!strcmp(requested, "POCSAG")) {
      out[0] = "POCSAG512";
      out[1] = "POCSAG1200";
      out[2] = "POCSAG2400";
      return 3;
   }
   if (!strcmp(requested, "TONES")) {
      out[0] = "DTMF";
      out[1] = "ZVEI1";
      out[2] = "EEA";
      out[3] = "CCIR";
      return 4;
   }
   for (size_t i = 0; i < sizeof(demods) / sizeof(*demods); i++) {
      if (!strcmp(requested, demods[i])) {
         out[0] = demods[i];
         return 1;
      }
   }
   return 0;
}
/* Band-limited fractional delay interpolation, 33-tap raised-cosine window.
 * 16kHz audio has no content above 8kHz; do not invent 9600-baud HQ data. */
typedef struct {
   double ring[HISTORY];
   uint64_t received;
   double next;
   double input_rate;
} resampler_t;
static double sinc(double x) {
   if (fabs(x) < 1e-12) {
      return 1.0;
   }
   return sin(3.141592653589793 * x) / (3.141592653589793 * x);
}
static void append_sample(resampler_t *r, int16_t sample, uint8_t *queue, size_t *used) {
   r->ring[r->received % HISTORY] = (double)sample;
   r->received++;
   while (r->next + (double)HALF < (double)r->received) {
      /* Anti-alias filter for real 44.1/48k captures when downsampling.
       * The cutoff is relative to the input Nyquist; no 16k detour. */
      const double cutoff = 0.94 * fmin(1.0, MM_RATE / r->input_rate);
      long center = (long)floor(r->next);
      double sum = 0.0, weight = 0.0;
      for (long k = center - HALF; k <= center + HALF; k++) {
         double d = r->next - (double)k;
         if (fabs(d) > HALF) {
            continue;
         }
         double w = 0.5 + 0.5 * cos(3.141592653589793 * d / HALF);
         double tap = cutoff * sinc(cutoff * d) * w;
         if (k >= 0 && (uint64_t)k < r->received) {
            sum += r->ring[(unsigned long)k % HISTORY] * tap;
         }
         weight += tap;
      }
      if (fabs(weight) > 1e-12) {
         sum /= weight;
      }
      if (sum > 32767.0) {
         sum = 32767.0;
      }
      if (sum < -32768.0) {
         sum = -32768.0;
      }
      int16_t pcm = (int16_t)lrint(sum);
      if (queue && *used + 2 <= QUEUE_BYTES) {
         queue[(*used)++] = (uint8_t)pcm;
         queue[(*used)++] = (uint8_t)((uint16_t)pcm >> 8);
      }
      r->next += r->input_rate / MM_RATE;
   }
}
static int spawn(const char *const *names, unsigned count, int *in, int *out, pid_t *pid) {
   int to[2], from[2];
   if (pipe(to)) {
      return -1;
   }
   if (pipe(from)) {
      close(to[0]);
      close(to[1]);
      return -1;
   }
   pid_t child = fork();
   if (child < 0) {
      close(to[0]);
      close(to[1]);
      close(from[0]);
      close(from[1]);
      return -1;
   }
   if (child == 0) {
      if (dup2(to[0], STDIN_FILENO) < 0 || dup2(from[1], STDOUT_FILENO) < 0) {
         _exit(127);
      }
      close(to[0]);
      close(to[1]);
      close(from[0]);
      close(from[1]);
      close(3);
      close(4);
      close(5); /* no raw radio, control or TX lease */
      signal(SIGPIPE, SIG_DFL);
      const char *argv[2 * MM_MAX_DEMODS + 6];
      unsigned n = 0;
      argv[n++] = "multimon-ng";
      argv[n++] = "-q";
      argv[n++] = "-t";
      argv[n++] = "raw";
      for (unsigned i = 0; i < count; i++) {
         argv[n++] = "-a";
         argv[n++] = names[i];
      }
      argv[n++] = "-";
      argv[n] = NULL;
      execvp(argv[0], (char *const *)argv);
      _exit(127);
   }
   close(to[0]);
   close(from[1]);
   *in = to[1];
   *out = from[0];
   *pid = child;
   if (nonblock(*in) || nonblock(*out) || nonblock(4)) {
      close(*in);
      close(*out);
      kill(child, SIGTERM);
      waitpid(child, NULL, 0);
      return -1;
   }
   return 0;
}
/* Upstream lines may include untrusted payloads, escape sequences or control
 * bytes. Avoid passing terminal controls or invalid JSON to the event bus. */
static void emit_record(const char *raw, size_t len, const char *fallback) {
   if (!len) {
      return;
   }
   char mode[32];
   snprintf(mode, sizeof(mode), "%s", fallback);
   const char *colon = memchr(raw, ':', len);
   if (colon && colon > raw && (size_t)(colon - raw) < sizeof(mode)) {
      bool valid = true;
      for (const char *p = raw; p < colon; p++) {
         if (!((*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_')) {
            valid = false;
         }
      }
      if (valid) {
         memcpy(mode, raw, (size_t)(colon - raw));
         mode[colon - raw] = 0;
      }
   }
   char escaped[650];
   size_t j = 0;
   for (size_t i = 0; i < len && j + 7 < sizeof(escaped); i++) {
      unsigned char c = (unsigned char)raw[i];
      if (c < 32 || c == 127 || c >= 128) {
         continue;
      }
      if (c == '\\' || c == '"') {
         escaped[j++] = '\\';
      }
      escaped[j++] = (char)c;
   }
   if (!j) {
      return;
   }
   escaped[j] = 0;
   char json[768];
   int n = snprintf(json, sizeof(json), "{\"type\":\"multimon.decode\",\"mode\":\"%s\",\"text\":\"%s\"}\n", mode, escaped);
   if (n > 0 && (size_t)n < sizeof(json)) {
      /* One small nonblocking write per line. Drop if the subscriber is slow. */
      if (write(STDOUT_FILENO, json, (size_t)n) != (ssize_t)n) {
         return;
      }
   }
}
int main(int argc, char **argv) {
   const char *requested = (argc == 2 || argc == 3) ? argv[1] : NULL;
   double input_rate = 16000.0;
   if (argc == 3) {
      if (!strcmp(argv[2], "16000")) {
         input_rate = 16000.0;
      } else if (!strcmp(argv[2], "44100")) {
         input_rate = 44100.0;
      } else if (!strcmp(argv[2], "48000")) {
         input_rate = 48000.0;
      } else {
         requested = NULL;
      }
   }
   const char *names[MM_MAX_DEMODS] = {0};
   int count = requested ? selected(requested, names) : 0;
   if (count < 1) {
      fprintf(stderr, "Usage: rrmodem-multimon DTMF|EAS|POCSAG|POCSAG1200|FLEX|TONES|... [16000|44100|48000] (RX only)\n");
      return 2;
   }
   signal(SIGPIPE, SIG_IGN);
   signal(SIGTERM, on_signal);
   signal(SIGINT, on_signal);
   (void)nonblock(STDOUT_FILENO);
   int child_in = -1, child_out = -1;
   pid_t child = -1;
   if (spawn(names, (unsigned)count, &child_in, &child_out, &child)) {
      perror("rrmodem-multimon: child launch");
      return 1;
   }
   uint8_t input[4096], queue[QUEUE_BYTES];
   size_t used = 0;
   char line[320];
   size_t line_len = 0;
   bool dropping = false;
   bool input_eof = false, output_eof = false, control_eof = false, flushed = false, odd = false;
   uint8_t low = 0;
   resampler_t resampler = {.input_rate = input_rate};
   unsigned drain_ticks = 0;
   int status = 0;
   bool reaped = false;
   while (running && !output_eof) {
      struct pollfd fds[4] = {{input_eof ? -1 : 4, input_eof ? 0 : POLLIN, 0},
                              {child_out, POLLIN, 0},
                              {child_in, used ? POLLOUT : 0, 0},
                              {control_eof ? -1 : STDIN_FILENO, control_eof ? 0 : POLLIN, 0}};
      int rc = poll(fds, 4, 100);
      if (rc < 0) {
         if (errno == EINTR) {
            continue;
         }
         break;
      }
      if (fds[3].revents & POLLIN) {
         char discarded[256];
         if (read(STDIN_FILENO, discarded, sizeof(discarded)) <= 0) {
            control_eof = true;
         }
      }
      if (fds[3].revents & (POLLHUP | POLLERR)) {
         control_eof = true;
      }
      if (fds[0].revents & POLLIN) {
         ssize_t n = read(4, input, sizeof(input));
         if (n == 0) {
            input_eof = true;
         } else if (n > 0) {
            for (ssize_t i = 0; i < n; i++) {
               if (!odd) {
                  low = input[i];
                  odd = true;
                  continue;
               }
               int16_t pcm = (int16_t)((uint16_t)low | ((uint16_t)input[i] << 8));
               odd = false;
               if (used + 128 < sizeof(queue)) {
                  append_sample(&resampler, pcm, queue, &used);
               } else { /* preserve timing on overload without blocking capture */
                  append_sample(&resampler, pcm, NULL, &used);
               }
            }
         }
      }
      if ((fds[0].revents & POLLHUP) && !(fds[0].revents & POLLIN)) {
         input_eof = true;
      }
      if ((fds[2].revents & POLLOUT) && used) {
         ssize_t n = write(child_in, queue, used);
         if (n > 0) {
            used -= (size_t)n;
            memmove(queue, queue + n, used);
         } else if (n < 0 && errno != EAGAIN && errno != EINTR) {
            break;
         }
      }
      if (input_eof && child_in >= 0 && !used && !flushed) {
         /* Flush the FIR group delay without changing the source's rate. */
         for (unsigned k = 0; k < HALF; k++) {
            append_sample(&resampler, 0, queue, &used);
         }
         flushed = true;
      }
      if (input_eof && flushed && child_in >= 0 && !used) {
         close(child_in);
         child_in = -1;
      }
      if (fds[1].revents & POLLIN) {
         char chunk[1024];
         ssize_t n = read(child_out, chunk, sizeof(chunk));
         if (n == 0) {
            output_eof = true;
         } else if (n > 0) {
            for (ssize_t i = 0; i < n; i++) {
               unsigned char c = (unsigned char)chunk[i];
               if (c == '\n') {
                  if (!dropping) {
                     emit_record(line, line_len, requested);
                  }
                  line_len = 0;
                  dropping = false;
               } else if (c == '\r') {
                  continue;
               } else if (c < 32 && c != '\t') {
                  continue;
               } else if (!dropping && line_len + 1 < sizeof(line)) {
                  line[line_len++] = (char)c;
               } else {
                  dropping = true;
               }
            }
         }
      }
      if ((fds[1].revents & (POLLHUP | POLLERR | POLLNVAL)) && !(fds[1].revents & POLLIN)) {
         output_eof = true;
      }
      if (!reaped && waitpid(child, &status, WNOHANG) == child) {
         reaped = true;
      }
      if (input_eof && ++drain_ticks > 100) {
         break;
      }
   }
   if (line_len && !dropping) {
      emit_record(line, line_len, requested);
   }
   if (child_in >= 0) {
      close(child_in);
   }
   close(child_out);
   if (!reaped) {
      kill(child, SIGTERM);
      while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
      }
   }
   if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
      fprintf(stderr, "rrmodem-multimon: multimon-ng exit status %d\n", WEXITSTATUS(status));
      return 1;
   }
   return 0;
}
