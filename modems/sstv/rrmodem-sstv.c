// SPDX-License-Identifier: GPL-2.0-only
/* Isolated RX-only SSTV decoder using brainwagon/sstv-ref C DSP.
 * FD 4 is 16 kHz mono signed little-endian PCM. FD 1 emits bounded RGB
 * SSTV_BEGIN/LINE/END pixel events; optional PPM archive is host-local.
 * No TX or PTT output is opened.
 * The upstream source is an explicit opt-in dependency: see README.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "sstv_decode.h"
#include "ppm.h"
#include "martin_modes.h"
#include "scottie_modes.h"
#include "robot_modes.h"
#include "robot_bw_modes.h"
#include "pd_modes.h"

#define RATE 16000
#define READ_SAMPLES 2048
#define SEARCH_PERIOD RATE
#define SEARCH_KEEP (RATE * 3)
#define PREVIEW_ROWS 64u
#define LEVEL_WINDOW (RATE / 2)
#define MAX_SECONDS 300
#define MAX_SAMPLES (RATE * MAX_SECONDS)
#define QUIET_SECONDS 6
#define NO_PCM_SECONDS 8
#define QUIET_RMS 0.004

typedef struct {
   int vis, width, height, system;
   double component_ms, line_ms;
   const char *name;
} sstv_mode_t;
/* Whole-image durations include a conservative small margin. The worker
 * does not wait for EOF (radio RX streams remain connected indefinitely). */
static const sstv_mode_t modes[] = {
   {MARTIN_M1_VIS, MARTIN_M1_WIDTH, MARTIN_M1_HEIGHT, 0, MARTIN_M1_COLOR_MS, 0, "m1"},
   {MARTIN_M2_VIS, MARTIN_M2_WIDTH, MARTIN_M2_HEIGHT, 0, MARTIN_M2_COLOR_MS, 0, "m2"},
   {MARTIN_M3_VIS, MARTIN_M3_WIDTH, MARTIN_M3_HEIGHT, 0, MARTIN_M3_COLOR_MS, 0, "m3"},
   {MARTIN_M4_VIS, MARTIN_M4_WIDTH, MARTIN_M4_HEIGHT, 0, MARTIN_M4_COLOR_MS, 0, "m4"},
   {SCOTTIE_S1_VIS, SCOTTIE_S1_WIDTH, SCOTTIE_S1_HEIGHT, 1, SCOTTIE_S1_COLOR_MS, 0, "s1"},
   {SCOTTIE_S2_VIS, SCOTTIE_S2_WIDTH, SCOTTIE_S2_HEIGHT, 1, SCOTTIE_S2_COLOR_MS, 0, "s2"},
   {SCOTTIE_S3_VIS, SCOTTIE_S3_WIDTH, SCOTTIE_S3_HEIGHT, 1, SCOTTIE_S3_COLOR_MS, 0, "s3"},
   {SCOTTIE_S4_VIS, SCOTTIE_S4_WIDTH, SCOTTIE_S4_HEIGHT, 1, SCOTTIE_S4_COLOR_MS, 0, "s4"},
   {ROBOT_12_VIS, ROBOT_12_WIDTH, ROBOT_12_HEIGHT, 2, 0, ROBOT_12_SYNC_MS + ROBOT_12_PORCH_MS + ROBOT_12_Y_MS + ROBOT_12_C_MS + 12, "r12"},
   {ROBOT_24_VIS, ROBOT_24_WIDTH, ROBOT_24_HEIGHT, 2, 0, ROBOT_24_SYNC_MS + ROBOT_24_PORCH_MS + ROBOT_24_Y_MS + ROBOT_24_C_MS + ROBOT_24_SEP_MS + 12, "r24"},
   {ROBOT_36_VIS, ROBOT_36_WIDTH, ROBOT_36_HEIGHT, 2, 0,
    ROBOT_36_SYNC_MS + ROBOT_36_PORCH_MS + ROBOT_36_Y_MS + ROBOT_36_C_MS + ROBOT_36_SEP_MS + ROBOT_36_SEP_PORCH_MS + 15, "r36"},
   {ROBOT_72_VIS, ROBOT_72_WIDTH, ROBOT_72_HEIGHT, 2, 0,
    ROBOT_72_SYNC_MS + ROBOT_72_PORCH_MS + ROBOT_72_Y_MS + ROBOT_72_C_MS + ROBOT_72_SEP_MS + ROBOT_72_SEP_PORCH_MS + 15, "r72"},
   {ROBOT_BW8_VIS, ROBOT_BW8_WIDTH, ROBOT_BW8_HEIGHT, 3, ROBOT_BW8_Y_MS, ROBOT_BW8_SYNC_MS + ROBOT_BW8_PORCH_MS + ROBOT_BW8_Y_MS, "rb8"},
   {ROBOT_BW12_VIS, ROBOT_BW12_WIDTH, ROBOT_BW12_HEIGHT, 3, ROBOT_BW12_Y_MS, ROBOT_BW12_SYNC_MS + ROBOT_BW12_PORCH_MS + ROBOT_BW12_Y_MS, "rb12"},
   {ROBOT_BW24_VIS, ROBOT_BW24_WIDTH, ROBOT_BW24_HEIGHT, 3, ROBOT_BW24_Y_MS, ROBOT_BW24_SYNC_MS + ROBOT_BW24_PORCH_MS + ROBOT_BW24_Y_MS, "rb24"},
   {ROBOT_BW36_VIS, ROBOT_BW36_WIDTH, ROBOT_BW36_HEIGHT, 3, ROBOT_BW36_Y_MS, ROBOT_BW36_SYNC_MS + ROBOT_BW36_PORCH_MS + ROBOT_BW36_Y_MS, "rb36"},
   {PD50_VIS, PD50_WIDTH, PD50_HEIGHT, 4, PD50_COMPONENT_MS, 0, "pd50"},
   {PD90_VIS, PD90_WIDTH, PD90_HEIGHT, 4, PD90_COMPONENT_MS, 0, "pd90"},
   {PD120_VIS, PD120_WIDTH, PD120_HEIGHT, 4, PD120_COMPONENT_MS, 0, "pd120"},
   {PD160_VIS, PD160_WIDTH, PD160_HEIGHT, 4, PD160_COMPONENT_MS, 0, "pd160"},
   {PD180_VIS, PD180_WIDTH, PD180_HEIGHT, 4, PD180_COMPONENT_MS, 0, "pd180"},
   {PD240_VIS, PD240_WIDTH, PD240_HEIGHT, 4, PD240_COMPONENT_MS, 0, "pd240"}};
static const sstv_mode_t *mode_for_vis(int id) {
   for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
      if (modes[i].vis == id) {
         return &modes[i];
      }
   }
   return NULL;
}
static size_t image_samples(const sstv_mode_t *m) {
   double ms = 0.;
   if (m->system == 0) {
      ms = m->height * (MARTIN_SYNC_MS + 4 * MARTIN_GAP_MS + 3 * m->component_ms);
   } else if (m->system == 1) {
      ms = m->height * (SCOTTIE_SYNC_MS + 4 * SCOTTIE_GAP_MS + 3 * m->component_ms);
   } else if (m->system == 4) {
      ms = (m->height / 2) * (PD_SYNC_MS + 5 * PD_GAP_MS + 4 * m->component_ms);
   } else {
      ms = m->height * m->line_ms;
   }
   /* The VIS detector's start is after the header; allow trailing slack. */
   ms += 1500.;
   size_t count = (size_t)ceil(ms * RATE / 1000.);
   return count > MAX_SAMPLES ? MAX_SAMPLES : count;
}
static int decode_image(const sstv_mode_t *mode, float *samples, size_t count, unsigned char *pixels) {
   if (count > INT_MAX) {
      return 1;
   }
   if (mode->system == 0) {
      return decode_martin(samples, (int)count, RATE, mode->width, mode->height, mode->component_ms, pixels);
   }
   if (mode->system == 1) {
      return decode_scottie(samples, (int)count, RATE, mode->width, mode->height, mode->component_ms, pixels);
   }
   if (mode->system == 2) {
      return decode_robot_color(samples, (int)count, RATE, mode->width, mode->height, mode->name, pixels);
   }
   if (mode->system == 3) {
      double sync = mode->line_ms - mode->component_ms;
      return decode_robot_bw(samples, (int)count, RATE, mode->width, mode->height, mode->component_ms, 0., sync, pixels);
   }
   return decode_pd(samples, (int)count, RATE, mode->width, mode->height, mode->component_ms, pixels);
}
/* Create an XDG directory hierarchy without assuming ~/.local exists.
 * Refuse existing non-directory path components. */
static int mkdir_tree(const char *path) {
   if (!path || *path != '/') {
      return -1;
   }
   char copy[PATH_MAX];
   if (snprintf(copy, sizeof(copy), "%s", path) >= (int)sizeof(copy)) {
      return -1;
   }
   for (char *p = copy + 1;; p++) {
      if (*p != '/' && *p != 0) {
         continue;
      }
      char saved = *p;
      *p = 0;
      if (*copy && mkdir(copy, 0700) < 0 && errno != EEXIST) {
         return -1;
      }
      struct stat st;
      if (stat(copy, &st) < 0 || !S_ISDIR(st.st_mode)) {
         return -1;
      }
      *p = saved;
      if (!saved) {
         break;
      }
   }
   return 0;
}
static int make_dir(char *out, size_t capacity) {
   const char *base = getenv("XDG_DATA_HOME");
   char fallback[PATH_MAX];
   if (!base || base[0] != '/') {
      const char *home = getenv("HOME");
      if (!home || home[0] != '/') {
         return -1;
      }
      if (snprintf(fallback, sizeof(fallback), "%s/.local/share", home) >= (int)sizeof(fallback)) {
         return -1;
      }
      base = fallback;
   }
   char root[PATH_MAX];
   if (snprintf(root, sizeof(root), "%s/rustyrig", base) >= (int)sizeof(root)) {
      return -1;
   }
   if (mkdir_tree(base) < 0 || mkdir_tree(root) < 0 || snprintf(out, capacity, "%s/sstv", root) >= (int)capacity || mkdir_tree(out) < 0) {
      return -1;
   }
   return 0;
}
/* Limit each record below the existing 256-byte SOCK_SEQPACKET worker IPC
 * receive size. 32 RGB pixels = 192 hex chars plus a bounded header. */
static void publish_rows(const sstv_mode_t *mode, const unsigned char *image, unsigned long id, unsigned first, unsigned end) {
   static const char digits[] = "0123456789abcdef";
   for (unsigned row = first; row < end; row++) {
      const unsigned char *src = image + (size_t)row * (size_t)mode->width * 3;
      for (unsigned offset = 0; offset < (unsigned)mode->width; offset += 32) {
         unsigned count = (unsigned)mode->width - offset;
         if (count > 32) {
            count = 32;
         }
         char hex[32 * 6 + 1];
         for (unsigned i = 0; i < count * 3; i++) {
            unsigned char value = src[(size_t)offset * 3 + i];
            hex[2 * i] = digits[value >> 4];
            hex[2 * i + 1] = digits[value & 15];
         }
         hex[count * 6] = 0;
         printf("SSTV_LINE %lu %u %d %u %u %s\n", id, row, mode->width, offset, count, hex);
         fflush(stdout); /* one IPC packet per bounded fragment */
      }
   }
}
/* Estimate rows with complete source samples. The preview intentionally lags
 * one row and never emits pixels based on an incomplete audio segment. */
static unsigned rows_complete(const sstv_mode_t *mode, size_t samples) {
   double ms = 0.;
   if (mode->system == 0) {
      ms = MARTIN_SYNC_MS + 4 * MARTIN_GAP_MS + 3 * mode->component_ms;
   } else if (mode->system == 1) {
      ms = SCOTTIE_SYNC_MS + 4 * SCOTTIE_GAP_MS + 3 * mode->component_ms;
   } else if (mode->system == 4) {
      ms = (PD_SYNC_MS + 5 * PD_GAP_MS + 4 * mode->component_ms) / 2.;
   } else {
      ms = mode->line_ms;
   }
   if (ms <= 0.) {
      return 0;
   }
   double elapsed = (double)samples * 1000. / RATE;
   /* A trailing 150 ms guard covers VIS and first sync alignment. */
   if (elapsed <= 150.) {
      return 0;
   }
   unsigned rows = (unsigned)((elapsed - 150.) / ms);
   if (mode->system == 4) {
      rows &= ~1u; /* PD encodes two rows per pass. */
   }
   if (rows > (unsigned)mode->height) {
      rows = (unsigned)mode->height;
   }
   return rows;
}
/* Decode a *completed prefix* with the upstream decoder's regular methods.
 * A fixed 64-row cadence bounds CPU work, and every pixel is sent once.
 * No third-party source modifications or unsafe partial line reads. */
static unsigned publish_preview(const sstv_mode_t *mode, float *samples, size_t length, unsigned char *image, unsigned long serial, unsigned published,
                                bool final) {
   unsigned ready = final ? (unsigned)mode->height : rows_complete(mode, length);
   if (ready <= published || (!final && ready - published < PREVIEW_ROWS)) {
      return published;
   }
   if (!final) {
      ready = (ready / PREVIEW_ROWS) * PREVIEW_ROWS;
   }
   sstv_mode_t prefix = *mode;
   prefix.height = (int)ready;
   if (decode_image(&prefix, samples, length, image) != 0) {
      return published;
   }
   publish_rows(mode, image, serial, published, ready);
   printf("SSTV_PROGRESS %lu %u %u\n", serial, ready, (unsigned)mode->height);
   fflush(stdout);
   return ready;
}
static void archive_image(const sstv_mode_t *mode, unsigned char *image, const char *directory, unsigned long serial) {
   if (!directory) {
      return;
   }
   char path[PATH_MAX];
   if (snprintf(path, sizeof(path), "%s/sstv-%s-%ld-%lu.ppm", directory, mode->name, (long)time(NULL), serial) < (int)sizeof(path) &&
       write_ppm(path, mode->width, mode->height, image) != 0) {
      fprintf(stderr, "rrmodem-sstv: optional archive failed\n");
   }
}

/* Abort with a matching END for every BEGIN. Partial image remains in GTK
 * scrollback, but is not archived as a successful completed image. */
static void abort_picture(const sstv_mode_t **active, unsigned char **image, size_t *expected, unsigned *emitted, unsigned long serial, const char *reason) {
   if (*active && *image) {
      printf("SSTV_ERROR %lu %s\n", serial, reason);
      printf("SSTV_END %lu\n", serial);
      fflush(stdout);
   }
   free(*image);
   *image = NULL;
   *active = NULL;
   *expected = 0;
   *emitted = 0;
}
static uint64_t monotonic_milliseconds(void) {
   struct timespec now;
   if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) {
      return 0;
   }
   return (uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u;
}
static void keep_search_tail(float *buffer, size_t *length) {
   size_t keep = *length > SEARCH_KEEP ? SEARCH_KEEP : *length;
   memmove(buffer, buffer + *length - keep, keep * sizeof(*buffer));
   *length = keep;
}

int main(void) {
   char directory[PATH_MAX];
   const char *archive = getenv("RR_SSTV_ARCHIVE");
   const char *output_directory = NULL;
   if (archive && !strcmp(archive, "1")) {
      if (make_dir(directory, sizeof(directory)) < 0) {
         fprintf(stderr, "rrmodem-sstv: cannot create archive directory\n");
         return 1;
      }
      output_directory = directory;
   }
   float *buffer = malloc(MAX_SAMPLES * sizeof(*buffer));
   if (!buffer) {
      return 1;
   }
   size_t length = 0, last_probe = 0, expected = 0;
   size_t active_probe = 0, candidate_at = 0;
   int candidate_mode = 0, candidate_hits = 0;
   const sstv_mode_t *active = NULL;
   unsigned long serial = 0;
   unsigned emitted = 0;
   unsigned char *image = NULL;
   double level_sum = 0., level_peak = 0.;
   unsigned level_count = 0, level_clipped = 0;
   size_t quiet_samples = 0;
   double image_rms_reference = 0.;
   uint64_t last_pcm_ms = monotonic_milliseconds();
   unsigned char raw[READ_SAMPLES * 2 + 1];
   unsigned char left = 0;
   int pending = 0;
   for (;;) {
      struct pollfd input = {.fd = 4, .events = POLLIN};
      int ready = poll(&input, 1, 500);
      if (ready < 0) {
         if (errno == EINTR) {
            continue;
         }
         break;
      }
      if (!ready) {
         uint64_t now = monotonic_milliseconds();
         if (active && image && now && last_pcm_ms && now >= last_pcm_ms + NO_PCM_SECONDS * 1000u) {
            abort_picture(&active, &image, &expected, &emitted, serial, "No PCM for 8 seconds; picture aborted");
            keep_search_tail(buffer, &length);
            last_probe = active_probe = 0;
            candidate_hits = 0;
            quiet_samples = 0;
         }
         continue;
      }
      if (!(input.revents & POLLIN)) {
         if (input.revents & (POLLHUP | POLLERR | POLLNVAL)) {
            break;
         }
         continue;
      }
      ssize_t bytes = read(4, raw, sizeof(raw));
      if (bytes == 0) {
         break;
      }
      if (bytes < 0) {
         if (errno == EINTR || errno == EAGAIN) {
            continue;
         }
         break;
      }
      last_pcm_ms = monotonic_milliseconds();
      for (ssize_t i = 0; i < bytes; i++) {
         if (!pending) {
            left = raw[i];
            pending = 1;
            continue;
         }
         int16_t pcm = (int16_t)((unsigned)left | ((unsigned)raw[i] << 8));
         pending = 0;
         if (length == MAX_SAMPLES) {
            /* Malformed VIS must not leak an image or leave GTK waiting. */
            abort_picture(&active, &image, &expected, &emitted, serial, "Maximum receive buffer reached; picture aborted");
            keep_search_tail(buffer, &length);
            last_probe = 0;
            quiet_samples = 0;
         }
         buffer[length++] = (float)pcm / 32768.f;
         double amplitude = fabs((double)pcm / 32768.);
         level_sum += amplitude * amplitude;
         if (amplitude > level_peak) {
            level_peak = amplitude;
         }
         if (amplitude >= .995) {
            level_clipped++;
         }
         if (++level_count >= LEVEL_WINDOW) {
            double rms = sqrt(level_sum / level_count);
            if (active && image) {
               /* A legitimately quiet recording must not look like a
                * dropout. Require both low absolute RMS and at least
                * 22 dB loss relative to this image's established level. */
               if (rms > image_rms_reference) {
                  image_rms_reference = rms;
               } else {
                  image_rms_reference = fmax(rms, image_rms_reference * 0.999);
               }
               bool faded = image_rms_reference >= 0.0005 && rms < QUIET_RMS && rms < image_rms_reference * 0.08;
               quiet_samples = faded ? quiet_samples + level_count : 0;
            } else {
               quiet_samples = 0;
               image_rms_reference = 0.;
            }
            printf("SSTV_LEVEL %.1f %.1f %.2f\n", 20. * log10(fmax(rms, 1.e-6)), 20. * log10(fmax(level_peak, 1.e-6)), 100. * level_clipped / level_count);
            fflush(stdout);
            level_sum = level_peak = 0.;
            level_count = level_clipped = 0;
            if (active && image && quiet_samples >= QUIET_SECONDS * RATE) {
               abort_picture(&active, &image, &expected, &emitted, serial, "Audio silent for 6 seconds; picture aborted");
               keep_search_tail(buffer, &length);
               last_probe = active_probe = 0;
               candidate_hits = 0;
               quiet_samples = 0;
            }
         }
      }
      if (!active && length >= SEARCH_KEEP && (last_probe == 0 || length - last_probe >= SEARCH_PERIOD)) {
         last_probe = length;
         VISResult vis = find_vis_header(buffer, (int)length, RATE);
         if (vis.found && vis.start_sample > 0 && (size_t)vis.start_sample < length) {
            const sstv_mode_t *detected = mode_for_vis(vis.mode_id);
            if (detected) {
               size_t offset = (size_t)vis.start_sample;
               memmove(buffer, buffer + offset, (length - offset) * sizeof(*buffer));
               length -= offset;
               active = detected;
               expected = image_samples(active);
               image = calloc((size_t)active->width * (size_t)active->height, 3);
               if (!image) {
                  active = NULL;
                  expected = 0;
                  fprintf(stderr, "rrmodem-sstv: image allocation failed\n");
               } else {
                  serial++;
                  emitted = 0;
                  active_probe = 0;
                  candidate_hits = 0;
                  quiet_samples = 0;
                  image_rms_reference = 0.;
                  last_pcm_ms = monotonic_milliseconds();
                  printf("SSTV_BEGIN %lu %d %d %d %s\n", serial, active->width, active->height, active->vis, active->name);
                  fflush(stdout);
                  fprintf(stderr, "rrmodem-sstv: detected %s (VIS %d)\n", active->name, vis.mode_id);
               }
            }
         }
         if (!active && length > SEARCH_KEEP * 2) {
            memmove(buffer, buffer + length - SEARCH_KEEP, SEARCH_KEEP * sizeof(*buffer));
            length = SEARCH_KEEP;
            last_probe = 0;
         }
      }
      /* The next station may start before the damaged picture's nominal
       * duration ends. Probe only the newest 3-second window for a fresh
       * VIS header; require two consistent detections before interrupting
       * the active picture, avoiding single-pass VIS false positives. */
      if (active && image && length >= SEARCH_KEEP && (active_probe == 0 || length - active_probe >= RATE / 2)) {
         active_probe = length;
         size_t base = length - SEARCH_KEEP;
         VISResult fresh = find_vis_header(buffer + base, SEARCH_KEEP, RATE);
         const sstv_mode_t *next = fresh.found ? mode_for_vis(fresh.mode_id) : NULL;
         if (next && fresh.start_sample > 0 && (size_t)fresh.start_sample < SEARCH_KEEP) {
            size_t at = base + (size_t)fresh.start_sample;
            if (at >= RATE * 2 && at < length) {
               if (candidate_hits && candidate_mode == fresh.mode_id && at >= candidate_at - RATE / 10 && at <= candidate_at + RATE / 10) {
                  candidate_hits++;
               } else {
                  candidate_at = at;
                  candidate_mode = fresh.mode_id;
                  candidate_hits = 1;
               }
               if (candidate_hits >= 2) {
                  abort_picture(&active, &image, &expected, &emitted, serial, "New VIS header received; previous image interrupted");
                  memmove(buffer, buffer + at, (length - at) * sizeof(*buffer));
                  length -= at;
                  active = next;
                  expected = image_samples(active);
                  image = calloc((size_t)active->width * (size_t)active->height, 3);
                  if (!image) {
                     active = NULL;
                     expected = 0;
                     fprintf(stderr, "rrmodem-sstv: image allocation failed\n");
                  } else {
                     serial++;
                     emitted = 0;
                     quiet_samples = 0;
                     image_rms_reference = 0.;
                     printf("SSTV_BEGIN %lu %d %d %d %s\n", serial, active->width, active->height, active->vis, active->name);
                     fflush(stdout);
                  }
                  last_probe = active_probe = 0;
                  candidate_hits = 0;
               }
            }
         } else {
            candidate_hits = 0;
         }
      }
      if (active && image) {
         emitted = publish_preview(active, buffer, length, image, serial, emitted, length >= expected);
         if (length >= expected) {
            if (emitted == (unsigned)active->height) {
               archive_image(active, image, output_directory, serial);
            } else {
               printf("SSTV_ERROR %lu Decoder could not synchronize %s\n", serial, active->name);
               fflush(stdout);
            }
            printf("SSTV_END %lu\n", serial);
            fflush(stdout);
            free(image);
            image = NULL;
            /* Keep the tail for another VIS, without decoding the same image. */
            size_t keep = length > RATE ? RATE : length;
            memmove(buffer, buffer + length - keep, keep * sizeof(*buffer));
            length = keep;
            active = NULL;
            expected = 0;
            quiet_samples = 0;
            last_probe = 0;
         }
      }
   }
   if (active && image) {
      /* The upstream encoder ends exactly at the last SSTV line, while
       * the live-stream deadline adds 1.5 seconds of trailing slack.
       * On real EOF, finish only when the nominal frame audio arrived;
       * short/truncated captures must still report ERROR then END. */
      size_t slack = (size_t)(RATE * 3 / 2);
      size_t nominal = expected > slack ? expected - slack : expected;
      if (length + RATE / 5 >= nominal) {
         emitted = publish_preview(active, buffer, length, image, serial, emitted, true);
      }
      if (emitted == (unsigned)active->height) {
         archive_image(active, image, output_directory, serial);
         printf("SSTV_END %lu\n", serial);
         fflush(stdout);
      } else {
         abort_picture(&active, &image, &expected, &emitted, serial, "Input stopped before picture completed");
      }
   }
   free(image);
   free(buffer);
   return 0;
}
