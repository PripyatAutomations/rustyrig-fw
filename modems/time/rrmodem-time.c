// SPDX-License-Identifier: GPL-2.0-only
// Receive-only WWV/WWVH second-marker detector; never changes host time.
// FD4: mono S16LE at 16000, 44100 or 48000 Hz. FD1: JSONL event stream.
// Markers are *candidates*, not absolute UTC or a verified time-code decode.
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "wwv-bcd.h"

#define PI 3.14159265358979323846
static volatile sig_atomic_t running = 1;
static void stop_now(int x) {
   (void)x;
   running = 0;
}
typedef struct {
   int rate, freq;
   double cs, sn, dc, ds, i, q, alpha, peak;
   uint64_t sample, start, last_tick;
   unsigned consecutive;
   int have_last_tick, above, below, active;
   double sub_cs, sub_sn, sub_dc, sub_ds, sub_i, sub_q, sub_alpha;
   uint64_t frame_start;
   int frame_active, frame_second;
   signed char bits[60];
   double windows[4];
   unsigned window_count[4];
} detector;

static int parse_uint(const char *s, int lo, int hi) {
   char *end = NULL;
   errno = 0;
   long v = strtol(s, &end, 10);
   if (errno || end == s || *end || v < lo || v > hi) {
      return -1;
   }
   return (int)v;
}

static void emit_frame(detector *d) {
   rr_wwv_utc_t utc;
   if (!rr_wwv_decode_frame(d->bits, &utc)) {
      printf("{\"type\":\"time.frame_rejected\",\"station\":\"%s\","
             "\"reason\":\"invalid_or_missing_bcd\","
             "\"clock_eligible\":false}\n",
             d->freq == 1200 ? "WWVH" : "WWV");
      fflush(stdout);
      return;
   }
   printf("{\"type\":\"time.decode\",\"station\":\"%s\","
          "\"year\":%d,\"century_assumed\":true,"
          "\"day_of_year\":%d,\"hour\":%d,\"minute\":%d,"
          "\"utc_time\":\"%02d:%02d:00\",\"utc_at_stream_sample\":%llu,"
          "\"sample_rate\":%d,"
          "\"leap_warning\":%s,\"dut1_tenths\":%d,"
          "\"verified_utc\":false,\"clock_eligible\":false}\n",
          d->freq == 1200 ? "WWVH" : "WWV", 2000 + utc.year_2digit, utc.day_of_year, utc.hour, utc.minute, utc.hour, utc.minute,
          (unsigned long long)d->frame_start, d->rate, utc.leap_warning ? "true" : "false", utc.dut1_tenths);
   fflush(stdout);
}
static void finish_symbol(detector *d, int second) {
   if (second <= 0 || second >= 60) {
      return;
   }
   double power[4] = {0};
   for (int i = 0; i < 4; i++) {
      if (d->window_count[i]) {
         power[i] = d->windows[i] / d->window_count[i];
      }
   }
   double threshold = fmax(0.009, power[3] * 2.6);
   if (power[0] < threshold) {
      d->bits[second] = -1;
   } else if (power[1] < threshold) {
      d->bits[second] = 0;
   } else if (power[2] < threshold) {
      d->bits[second] = 1;
   } else {
      d->bits[second] = 2;
   }
}
static void subcarrier(detector *d, double x) {
   d->sub_i += d->sub_alpha * (x * d->sub_cs - d->sub_i);
   d->sub_q += d->sub_alpha * (x * d->sub_sn - d->sub_q);
   double old = d->sub_cs;
   d->sub_cs = d->sub_cs * d->sub_dc - d->sub_sn * d->sub_ds;
   d->sub_sn = d->sub_sn * d->sub_dc + old * d->sub_ds;
   if ((d->sample & 4095u) == 0) {
      double norm = hypot(d->sub_cs, d->sub_sn);
      if (norm > 1e-8) {
         d->sub_cs /= norm;
         d->sub_sn /= norm;
      }
   }
   if (!d->frame_active || d->sample < d->frame_start) {
      return;
   }
   uint64_t distance = d->sample - d->frame_start;
   unsigned second = (unsigned)(distance / d->rate);
   if (second >= 60) {
      if (d->frame_second >= 0 && d->frame_second < 60) {
         finish_symbol(d, d->frame_second);
      }
      emit_frame(d);
      d->frame_active = 0;
      return;
   }
   if ((int)second != d->frame_second) {
      if (d->frame_second >= 0) {
         finish_symbol(d, d->frame_second);
      }
      d->frame_second = (int)second;
      memset(d->windows, 0, sizeof(d->windows));
      memset(d->window_count, 0, sizeof(d->window_count));
   }
   unsigned ms = (unsigned)((distance % d->rate) * 1000 / d->rate);
   int window = ms >= 80 && ms < 150 ? 0 : ms >= 310 && ms < 430 ? 1 : ms >= 610 && ms < 740 ? 2 : ms >= 850 && ms < 940 ? 3 : -1;
   if (window >= 0) {
      d->windows[window] += 2 * hypot(d->sub_i, d->sub_q);
      d->window_count[window]++;
   }
}

static void emit(detector *d, double width_ms, int minute) {
   double interval_ms = 0.;
   if (d->have_last_tick) {
      interval_ms = 1000.0 * (d->start - d->last_tick) / d->rate;
      if (interval_ms >= 980. && interval_ms <= 1020.) {
         if (d->consecutive < UINT32_MAX) {
            d->consecutive++;
         }
      } else {
         d->consecutive = 0;
      }
   }
   d->last_tick = d->start;
   if (minute) {
      d->frame_start = d->start;
      d->frame_active = 1;
      d->frame_second = -1;
      for (int i = 0; i < 60; i++) {
         d->bits[i] = -1;
      }
      memset(d->windows, 0, sizeof(d->windows));
      memset(d->window_count, 0, sizeof(d->window_count));
   }
   d->have_last_tick = 1;
   // Receive timestamps include unknown capture/transport latency.
   // This stream reports phase candidates, NEVER an automatic clock correction.
   double elapsed = (double)d->start / d->rate;
   printf("{\"type\":\"%s\",\"station\":\"%s\",\"tone_hz\":%d,"
          "\"sample_index\":%llu,\"stream_seconds\":%.6f,"
          "\"width_ms\":%.2f,"
          "\"interval_ms\":%.3f,\"consecutive_seconds\":%u,"
          "\"verified_utc\":false,\"clock_eligible\":false}\n",
          minute ? "time.minute_marker" : "time.marker", d->freq == 1200 ? "WWVH" : "WWV", d->freq, (unsigned long long)d->start, elapsed, width_ms,
          interval_ms, d->consecutive);
   fflush(stdout);
}
static void process(detector *d, int16_t value) {
   double x = (double)value / 32768.0;
   subcarrier(d, x);
   d->i += d->alpha * (x * d->cs - d->i);
   d->q += d->alpha * (x * d->sn - d->q);
   double old = d->cs;
   d->cs = d->cs * d->dc - d->sn * d->ds;
   d->sn = d->sn * d->dc + old * d->ds;
   if ((d->sample & 4095u) == 0) {
      double norm = hypot(d->cs, d->sn);
      if (norm > 1e-8) {
         d->cs /= norm;
         d->sn /= norm;
      }
   }
   double level = 2 * hypot(d->i, d->q);
   d->peak = fmax(level, d->peak * 0.99999);
   // Require adequate tone amplitude; hysteresis suppresses chatter.
   int on = (level > 0.025 && level > d->peak * (d->active ? 0.22 : 0.38));
   if (on) {
      d->above++;
      d->below = 0;
   } else {
      d->below++;
      d->above = 0;
   }
   int min_samples = d->rate / 1000;
   if (!d->active && d->above >= min_samples) {
      d->active = 1;
      d->start = d->sample - (uint64_t)d->above + 1;
   } else if (d->active && d->below >= min_samples) {
      uint64_t stop = d->sample - (uint64_t)d->below + 1;
      double ms = 1000.0 * (stop - d->start) / d->rate;
      // Typical WWV/WWVH second pips are 5 ms; exclude the long minute tone.
      if (ms >= 3.0 && ms <= 30.0) {
         emit(d, ms, 0);
      } else if (ms >= 720.0 && ms <= 880.0) {
         emit(d, ms, 1);
      }
      d->active = 0;
   }
   d->sample++;
}
int main(int argc, char **argv) {
   if (argc > 3) {
      goto usage;
   }
   int rate = argc >= 2 ? parse_uint(argv[1], 16000, 48000) : 16000;
   int freq = argc >= 3 ? parse_uint(argv[2], 1000, 1200) : 1000;
   if ((rate != 16000 && rate != 44100 && rate != 48000) || (freq != 1000 && freq != 1200)) {
      goto usage;
   }
   detector d = {.rate = rate, .freq = freq, .cs = 1, .sub_cs = 1};
   double step = 2 * PI * freq / rate;
   d.dc = cos(step);
   d.ds = sin(step);
   d.alpha = 1 - exp(-1.0 / (0.00075 * rate));
   step = 2 * PI * 100 / rate;
   d.sub_dc = cos(step);
   d.sub_ds = sin(step);
   d.sub_alpha = 1 - exp(-1.0 / (0.012 * rate));
   signal(SIGINT, stop_now);
   signal(SIGTERM, stop_now);
   unsigned char bytes[4096], low = 0;
   int partial = 0;
   while (running) {
      struct pollfd p = {.fd = 4, .events = POLLIN};
      int rc = poll(&p, 1, 250);
      if (rc < 0) {
         if (errno == EINTR) {
            continue;
         }
         break;
      }
      if (!rc) {
         continue;
      }
      if (p.revents & POLLIN) {
         ssize_t n = read(4, bytes, sizeof(bytes));
         if (n < 0 && errno == EINTR) {
            continue;
         }
         if (n <= 0) {
            break;
         }
         for (ssize_t k = 0; k < n; k++) {
            if (!partial) {
               low = bytes[k];
               partial = 1;
               continue;
            }
            int16_t s = (int16_t)((uint16_t)low | ((uint16_t)bytes[k] << 8));
            partial = 0;
            process(&d, s);
         }
      }
      if ((p.revents & (POLLHUP | POLLERR | POLLNVAL)) && !(p.revents & POLLIN)) {
         break;
      }
   }
   return 0;
usage:
   fputs("Usage: rrmodem-time [16000|44100|48000] [1000=WWV|1200=WWVH] (RX only)\n", stderr);
   return 2;
}
