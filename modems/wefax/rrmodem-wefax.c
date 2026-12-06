// SPDX-License-Identifier: GPL-2.0-only
/* Receive-only HF WEFAX: 16 kHz signed little-endian PCM on worker FD 4.
 * Decode 1500..2300 Hz FM luminance at 1900 Hz center. IOC 576 or 288,
 * at 60/90/120/240 LPM. Output grayscale PGM pages to XDG data and
 * WEFAX_BEGIN/LINE/END self-contained events on stdout; optional local
 * PGM archive is unrelated to rendering or network delivery. No TX/PTT capability.
 *
 * This is a continuous-scanning decoder: tune the USB receiver so the
 * 1900 Hz center is in the audio passband. Phasing/IOC/LPM can be selected
 * when creating the block; automatic APT/phasing detection is future work.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define RATE 16000
#define MAX_LINES 1200
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static int mkdir_tree(const char *path) {
   if (!path || *path != '/') {
      return -1;
   }
   char copy[PATH_MAX];
   if (snprintf(copy, sizeof(copy), "%s", path) >= (int)sizeof(copy)) {
      return -1;
   }
   for (char *p = copy + 1;; p++) {
      if (*p != '/' && *p) {
         continue;
      }
      char c = *p;
      *p = 0;
      if (mkdir(copy, 0700) < 0 && errno != EEXIST) {
         return -1;
      }
      struct stat st;
      /* Ancestors such as / and /home may belong to root. Reject
       * symlinks, but check ownership only on our final output folder. */
      if (lstat(copy, &st) < 0 || !S_ISDIR(st.st_mode)) {
         return -1;
      }
      *p = c;
      if (!c) {
         break;
      }
   }
   return 0;
}
static int image_directory(char *path, size_t size) {
   const char *base = getenv("XDG_DATA_HOME");
   char fallback[PATH_MAX];
   if (!base || *base != '/') {
      const char *home = getenv("HOME");
      if (!home || *home != '/') {
         return -1;
      }
      if (snprintf(fallback, sizeof(fallback), "%s/.local/share", home) >= (int)sizeof(fallback)) {
         return -1;
      }
      base = fallback;
   }
   if (snprintf(path, size, "%s/rustyrig/wefax", base) >= (int)size) {
      return -1;
   }
   if (mkdir_tree(path) < 0) {
      return -1;
   }
   struct stat st;
   return lstat(path, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 077) ? 0 : -1;
}
/* Keep one PGM backing file per chart. Each scan line is written in place
 * and announced via the usual worker stdout / modem.decode pipeline. The
 * output is prefilled white so its PGM header stays valid while receiving. */
typedef struct {
   FILE *fp;
   char path[PATH_MAX];
   long offset;
   unsigned long id;
   unsigned rows, informative_rows, coherent_rows, width;
   uint8_t previous[64]; /* continuity evidence, not APT/phasing lock */
} chart_t;
static void chart_open(chart_t *chart, const char *directory, unsigned width, unsigned ioc, unsigned lpm, unsigned long id) {
   chart->id = id;
   chart->width = width;
   /* Saving a full PGM archive is optional. The raster event stream works
    * identically on an unprivileged local client and a remote server. */
   if (!directory ||
       snprintf(chart->path, sizeof(chart->path), "%s/wefax-%u-%u-%ld-%lu.pgm", directory, ioc, lpm, (long)time(NULL), id) >= (int)sizeof(chart->path)) {
      goto announce;
   }
   chart->fp = fopen(chart->path, "wx+");
   if (!chart->fp) {
      goto announce;
   }
   if (fprintf(chart->fp, "P5\n%u %04u\n255\n", width, MAX_LINES) <= 0 || (chart->offset = ftell(chart->fp)) < 0) {
      goto fail;
   }
   uint8_t blank[2048];
   memset(blank, 255, sizeof(blank));
   size_t left = (size_t)width * MAX_LINES;
   while (left) {
      size_t n = left < sizeof(blank) ? left : sizeof(blank);
      if (fwrite(blank, 1, n, chart->fp) != n) {
         goto fail;
      }
      left -= n;
   }
   goto announce;
fail:
   fclose(chart->fp);
   chart->fp = NULL;
   unlink(chart->path);
announce:
   printf("WEFAX_BEGIN %lu %u %u %u %u\n", id, width, MAX_LINES, ioc, lpm);
   fflush(stdout);
}
/* The image transport is self-contained: the worker sends each decoded
 * scanline in bounded 96-byte HEX fragments on its existing stdout event
 * channel. No consumer reads a local image file, so these same events can
 * later be forwarded through rrserver's modem event transport. */
static void chart_line(chart_t *chart, const uint8_t *pixels, unsigned width, unsigned line) {
   static const char digits[] = "0123456789abcdef";
   if (line >= MAX_LINES) {
      return;
   }
   unsigned low = 255, high = 0, near_white = 0, near_black = 0;
   for (unsigned x = 0; x < width; x++) {
      low = pixels[x] < low ? pixels[x] : low;
      high = pixels[x] > high ? pixels[x] : high;
      near_white += pixels[x] > 230;
      near_black += pixels[x] < 25;
   }
   chart->rows++;
   /* A varied raster is a useful hint but NEVER proof of valid WEFAX
    * synchronization. Flat/quiet lines must not generate a "saved image". */
   if (high >= low + 35 && near_white < width * 9 / 10 && near_black < width * 9 / 10) {
      chart->informative_rows++;
   }
   /* Adjacent fax rows generally retain spatial structure; independent
    * noise commonly has a much larger inter-row difference. Track sparse
    * samples to keep this test inexpensive. This is NOT a sync lock. */
   unsigned difference = 0;
   for (unsigned i = 0; i < 64; i++) {
      unsigned x = (unsigned)((uint64_t)i * (width - 1) / 63);
      uint8_t value = pixels[x];
      if (chart->rows > 1) {
         difference += (unsigned)abs((int)value - (int)chart->previous[i]);
      }
      chart->previous[i] = value;
   }
   if (chart->rows > 1 && difference < 64u * 42u) {
      chart->coherent_rows++;
   }
   if (chart->fp && fseek(chart->fp, chart->offset + (long)width * line, SEEK_SET) == 0) {
      if (fwrite(pixels, 1, width, chart->fp) == width) {
         fflush(chart->fp);
      }
   }
   /* rrclient/local.modem.c uses 256-byte SOCK_SEQPACKET reads.
    * A single stdout write must remain below that limit. */
   for (unsigned offset = 0; offset < width; offset += 96) {
      unsigned n = width - offset < 96 ? width - offset : 96;
      char encoded[96 * 2 + 1];
      for (unsigned i = 0; i < n; i++) {
         unsigned char value = pixels[offset + i];
         encoded[2 * i] = digits[value >> 4];
         encoded[2 * i + 1] = digits[value & 15];
      }
      encoded[2 * n] = 0;
      printf("WEFAX_LINE %lu %u %u %u %u %s\n", chart->id, line, width, offset, n, encoded);
      /* Separate packet for each fragment; buffered multi-line writes
       * can exceed rrclient's recv size and truncate a SEQPACKET. */
      fflush(stdout);
   }
}
static void chart_close(chart_t *chart) {
   if (!chart->id) {
      return;
   }
   /* This is candidate raster activity, NOT verified APT/phasing lock. */
   /* Require sustained spatial and temporal structure before keeping
    * an image candidate. Full verification still needs APT + phasing. */
   int candidate = chart->rows >= 80 && chart->informative_rows >= 24 && chart->coherent_rows >= 20;
   if (chart->fp) {
      if (!candidate || !chart->rows) {
         /* Silence/noise must not leave a phantom image on disk. */
         fclose(chart->fp);
         unlink(chart->path);
      } else {
         /* Archive only the received rows; rewrite fixed-width PGM height. */
         if (fseek(chart->fp, 0, SEEK_SET) == 0) {
            fprintf(chart->fp, "P5\n%u %04u\n255\n", chart->width, chart->rows);
         }
         fflush(chart->fp);
         if (ftruncate(fileno(chart->fp), chart->offset + (long)chart->width * chart->rows) != 0) {
            fprintf(stderr, "WEFAX: could not trim PGM archive\n");
         }
         fclose(chart->fp);
      }
      chart->fp = NULL;
   }
   printf("WEFAX_END %lu %u %u %s\n", chart->id, chart->rows, candidate ? chart->informative_rows : 0u, candidate ? "candidate" : "unverified");
   chart->id = 0;
   chart->rows = chart->informative_rows = chart->coherent_rows = 0;
   fflush(stdout);
}
int main(int argc, char **argv) {
   unsigned ioc = 576, lpm = 120;
   if (argc > 1 && (!strcmp(argv[1], "288") || !strcmp(argv[1], "576"))) {
      ioc = (unsigned)atoi(argv[1]);
   } else if (argc > 1) {
      fprintf(stderr, "WEFAX: IOC must be 288 or 576\n");
      return 2;
   }
   if (argc > 2 && (!strcmp(argv[2], "60") || !strcmp(argv[2], "90") || !strcmp(argv[2], "120") || !strcmp(argv[2], "240"))) {
      lpm = (unsigned)atoi(argv[2]);
   } else if (argc > 2) {
      fprintf(stderr, "WEFAX: invalid lines per minute\n");
      return 2;
   }
   if (argc > 3) {
      return 2;
   }
   char directory[PATH_MAX];
   const char *archive = NULL;
   if (!strcmp(getenv("RR_WEFAX_ARCHIVE") ? getenv("RR_WEFAX_ARCHIVE") : "", "1")) {
      if (image_directory(directory, sizeof(directory)) == 0) {
         archive = directory;
      } else {
         fprintf(stderr, "WEFAX: local archive unavailable; streaming continues\n");
      }
   }
   const unsigned width = (unsigned)lround(M_PI * ioc);
   uint8_t *pixels = malloc((size_t)width * MAX_LINES);
   if (!pixels) {
      return 1;
   }
   const double samples_per_line = (double)RATE * 60. / lpm;
   const double oscillator = 2. * M_PI * 1900. / RATE;
   double osc = 0., filtered_i = 0., filtered_q = 0., previous = 0.;
   double line_phase = 0., column_sum = 0.;
   unsigned line = 0, column = 0, column_samples = 0;
   unsigned long serial = 0;
   chart_t chart = {0};
   unsigned char raw[4096], low_byte = 0;
   int incomplete = 0;
   for (;;) {
      ssize_t count = read(4, raw, sizeof(raw));
      if (count == 0) {
         break;
      }
      if (count < 0) {
         if (errno == EINTR) {
            continue;
         }
         break;
      }
      for (ssize_t j = 0; j < count; j++) {
         if (!incomplete) {
            low_byte = raw[j];
            incomplete = 1;
            continue;
         }
         int16_t pcm = (int16_t)((unsigned)low_byte | ((unsigned)raw[j] << 8));
         incomplete = 0;
         double sample = (double)pcm / 32768.;
         /* Quadrature FM discriminator; smooth I/Q before unwrapping
          * phase to reject audio/image noise outside the 800 Hz channel. */
         double i = sample * cos(osc), q = -sample * sin(osc);
         osc += oscillator;
         if (osc >= 2. * M_PI) {
            osc -= 2. * M_PI;
         }
         filtered_i += .14 * (i - filtered_i);
         filtered_q += .14 * (q - filtered_q);
         double phase = atan2(filtered_q, filtered_i);
         double difference = remainder(phase - previous, 2. * M_PI);
         previous = phase;
         double hz = 1900. + difference * RATE / (2. * M_PI);
         /* Black 1500 Hz, white 2300 Hz on standard WEFAX FM. */
         double luminance = (hz - 1500.) * (255. / 800.);
         if (luminance < 0) {
            luminance = 0;
         }
         if (luminance > 255) {
            luminance = 255;
         }
         column_sum += luminance;
         column_samples++;
         line_phase += 1.;
         /* Fixed fractional timing avoids sample-count drift at 90 LPM. */
         unsigned next = (unsigned)(line_phase * width / samples_per_line);
         if (next > width) {
            next = width;
         }
         if (next > column && column < width) {
            uint8_t value = (uint8_t)lround(column_sum / column_samples);
            while (column < next) {
               pixels[(size_t)line * width + column++] = value;
            }
            column_sum = 0;
            column_samples = 0;
         }
         if (line_phase >= samples_per_line) {
            while (column < width) {
               pixels[(size_t)line * width + column++] = column_samples ? (uint8_t)lround(column_sum / column_samples) : 128;
            }
            if (!chart.id) {
               chart_open(&chart, archive, width, ioc, lpm, ++serial);
            }
            chart_line(&chart, pixels + (size_t)line * width, width, line);
            line++;
            line_phase -= samples_per_line;
            column = 0;
            column_sum = 0;
            column_samples = 0;
            if (line == MAX_LINES) {
               chart_close(&chart);
               line = 0;
            }
         }
      }
   }
   chart_close(&chart);
   free(pixels);
   return 0;
}
