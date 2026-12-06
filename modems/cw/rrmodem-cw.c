// SPDX-License-Identifier: GPL-2.0-only
/* CW/MCW audio Morse receive worker: FD4 mono S16LE (16/44.1/48 kHz),
 * FD1 bounded cw.decode JSON. No waveform output, FD5, rig or PTT access.
 * Fixed-WPM timing for now; adaptive tracking and interfering-carrier
 * rejection can be added without changing the protocol or policy.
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

#define PI 3.14159265358979323846
#define TEXT_MAX 176
static volatile sig_atomic_t running = 1;
static void sigstop(int signum) {
   (void)signum;
   running = 0;
}

typedef struct {
   const char *code;
   char ch;
} morse_code_t;
static const morse_code_t alphabet[] = {
   {".-", 'A'},     {"-...", 'B'},   {"-.-.", 'C'},   {"-..", 'D'},    {".", 'E'},      {"..-.", 'F'},   {"--.", 'G'},     {"....", 'H'},  {"..", 'I'},
   {".---", 'J'},   {"-.-", 'K'},    {".-..", 'L'},   {"--", 'M'},     {"-.", 'N'},     {"---", 'O'},    {".--.", 'P'},    {"--.-", 'Q'},  {".-.", 'R'},
   {"...", 'S'},    {"-", 'T'},      {"..-", 'U'},    {"...-", 'V'},   {".--", 'W'},    {"-..-", 'X'},   {"-.--", 'Y'},    {"--..", 'Z'},  {"-----", '0'},
   {".----", '1'},  {"..---", '2'},  {"...--", '3'},  {"....-", '4'},  {".....", '5'},  {"-....", '6'},  {"--...", '7'},   {"---..", '8'}, {"----.", '9'},
   {".-.-.-", '.'}, {"--..--", ','}, {"..--..", '?'}, {"-..-.", '/'},  {"-....-", '-'}, {"-...-", '='},  {".----.", 39},   {"-.--.", '('}, {"-.--.-", ')'},
   {".-..-.", '"'}, {"---...", ':'}, {"-.-.-.", ';'}, {"..--.-", '_'}, {".--.-.", '@'}, {"-.-.--", '!'}, {"...-..-", '$'}, {".-.-.", '+'}, {"-...-", '='}};
typedef struct {
   unsigned rate, center, wpm, shift;
   double dot, alpha, cs, sn, dc, ds, i, q, peak;
   double space_cs, space_sn, space_dc, space_ds, space_i, space_q;
   uint64_t samples, edge, change_at;
   bool key, proposed, have_letter, word_emitted;
   char pattern[12];
   unsigned pattern_len;
   char text[TEXT_MAX];
   unsigned used;
   uint64_t last_char;
} cw_t;

static bool numeric(const char *s, unsigned min, unsigned max, unsigned *out) {
   if (!s || !*s) {
      return false;
   }
   errno = 0;
   char *end = NULL;
   unsigned long n = strtoul(s, &end, 10);
   if (errno || end == s || *end || n < min || n > max) {
      return false;
   }
   *out = (unsigned)n;
   return true;
}
static bool init(cw_t *c, int argc, char **argv) {
   if (argc < 1 || argc > 5) {
      return false;
   }
   c->wpm = 20;
   c->center = 700;
   c->rate = 16000;
   if (argc >= 2 && !numeric(argv[1], 5, 60, &c->wpm)) {
      return false;
   }
   if (argc >= 3 && !numeric(argv[2], 300, 5000, &c->center)) {
      return false;
   }
   if (argc >= 4 && !numeric(argv[3], 16000, 48000, &c->rate)) {
      return false;
   }
   if (argc >= 5 && !numeric(argv[4], 250, 400, &c->shift)) {
      return false;
   }
   if (c->shift && c->shift != 250 && c->shift != 400) {
      return false;
   }
   if (c->shift && c->center < c->shift + 200) {
      return false;
   }
   if (c->rate != 16000 && c->rate != 44100 && c->rate != 48000) {
      return false;
   }
   if (c->center >= c->rate / 2 - 200) {
      return false;
   }
   c->dot = 1.2 * c->rate / c->wpm;
   c->alpha = 1. - exp(-1. / (0.008 * c->rate));
   double step = 2. * PI * c->center / c->rate;
   c->cs = 1.;
   c->dc = cos(step);
   c->ds = sin(step);
   c->space_cs = 1.;
   step = 2. * PI * (c->center - c->shift) / c->rate;
   c->space_dc = cos(step);
   c->space_ds = sin(step);
   return true;
}
static void emit(cw_t *c) {
   if (!c->used) {
      return;
   }
   char escaped[TEXT_MAX * 2 + 4];
   unsigned pos = 0;
   for (unsigned j = 0; j < c->used; j++) {
      char ch = c->text[j];
      if (ch == '"' || ch == '\\') {
         escaped[pos++] = '\\';
      }
      if (ch >= 32 && ch <= 126) {
         escaped[pos++] = ch;
      }
   }
   escaped[pos] = 0;
   char line[520];
   int n = snprintf(line, sizeof(line),
                    "{\"type\":\"cw.decode\",\"mode\":\"CW\",\"wpm\":%u,"
                    "\"center_hz\":%u,\"fsk_shift_hz\":%u,\"text\":\"%s\"}\n",
                    c->wpm, c->center, c->shift, escaped);
   if (n > 0 && (size_t)n < sizeof(line)) {
      if (write(STDOUT_FILENO, line, (size_t)n) != (ssize_t)n) { /* drop */
      }
   }
   c->used = 0;
}
static void putchar_out(cw_t *c, char ch) {
   if (c->used + 1 >= TEXT_MAX) {
      emit(c);
   }
   c->text[c->used++] = ch;
   c->last_char = c->samples;
}
static void end_letter(cw_t *c) {
   if (!c->pattern_len) {
      return;
   }
   c->pattern[c->pattern_len] = 0;
   char decoded = 0;
   for (size_t j = 0; j < sizeof(alphabet) / sizeof(alphabet[0]); j++) {
      if (!strcmp(c->pattern, alphabet[j].code)) {
         decoded = alphabet[j].ch;
         break;
      }
   }
   if (decoded) {
      putchar_out(c, decoded);
   }
   c->have_letter = decoded != 0;
   c->word_emitted = false;
   c->pattern_len = 0;
}
static void transition(cw_t *c, bool state, uint64_t at) {
   double length = (double)(at - c->edge);
   if (c->key) {
      if (length >= 0.3 * c->dot && length <= 5.2 * c->dot) {
         char symbol = length < 2.0 * c->dot ? '.' : '-';
         if (c->pattern_len < sizeof(c->pattern) - 1) {
            c->pattern[c->pattern_len++] = symbol;
         } else {
            c->pattern_len = 0;
         }
      } else {
         c->pattern_len = 0;
      }
   } else if (length >= 2.35 * c->dot) {
      end_letter(c);
      if (length >= 6.3 * c->dot && c->have_letter && !c->word_emitted) {
         putchar_out(c, ' ');
         c->word_emitted = true;
      }
   }
   c->key = state;
   c->edge = at;
}
static void sample(cw_t *c, int16_t pcm) {
   c->samples++;
   double x = (double)pcm / 32768.;
   c->i += c->alpha * (x * c->cs - c->i);
   c->q += c->alpha * (x * c->sn - c->q);
   double oldcs = c->cs;
   c->cs = c->cs * c->dc - c->sn * c->ds;
   c->sn = c->sn * c->dc + oldcs * c->ds;
   if ((c->samples & 4095u) == 0) {
      double norm = hypot(c->cs, c->sn);
      if (norm > 0.) {
         c->cs /= norm;
         c->sn /= norm;
      }
   }
   double level = 2. * hypot(c->i, c->q);
   double space_level = 0.;
   if (c->shift) {
      c->space_i += c->alpha * (x * c->space_cs - c->space_i);
      c->space_q += c->alpha * (x * c->space_sn - c->space_q);
      double oldspace = c->space_cs;
      c->space_cs = c->space_cs * c->space_dc - c->space_sn * c->space_ds;
      c->space_sn = c->space_sn * c->space_dc + oldspace * c->space_ds;
      if ((c->samples & 4095u) == 0) {
         double n = hypot(c->space_cs, c->space_sn);
         if (n > 0.) {
            c->space_cs /= n;
            c->space_sn /= n;
         }
      }
      space_level = 2. * hypot(c->space_i, c->space_q);
   }
   c->peak = fmax(fmax(level, space_level), c->peak * 0.999993);
   double threshold = c->peak * (c->key ? 0.22 : 0.34);
   bool detected = c->shift ? (c->peak >= 0.025 && level > 0.015 && level > space_level * (c->key ? 1.30 : 1.55) && level > threshold)
                            : (c->peak >= 0.025 && level > threshold && level > 0.012);
   if (detected != c->proposed) {
      c->proposed = detected;
      c->change_at = c->samples;
   }
   /* Reject sub-dot spikes without delaying transition timestamps. */
   if (c->proposed != c->key && c->samples - c->change_at >= (uint64_t)fmax(4., c->dot * 0.13)) {
      transition(c, c->proposed, c->change_at);
   }
   if (!c->key && c->pattern_len && c->samples - c->edge >= 3.0 * c->dot) {
      end_letter(c);
   }
   if (!c->key && c->have_letter && !c->word_emitted && c->samples - c->edge >= 7.0 * c->dot) {
      putchar_out(c, ' ');
      c->word_emitted = true;
      emit(c);
   }
   if (c->used && c->samples - c->last_char >= c->rate * 3u) {
      emit(c);
   }
}
int main(int argc, char **argv) {
   cw_t c = {0};
   if (!init(&c, argc, argv)) {
      fprintf(stderr, "Usage: rrmodem-cw [wpm=20] [tone=700] [16000|44100|48000] [FSK shift=250|400] (RX only)\n");
      return 2;
   }
   signal(SIGINT, sigstop);
   signal(SIGTERM, sigstop);
   signal(SIGPIPE, SIG_IGN);
   int flags = fcntl(STDOUT_FILENO, F_GETFL);
   if (flags >= 0) {
      (void)fcntl(STDOUT_FILENO, F_SETFL, flags | O_NONBLOCK);
   }
   unsigned char buf[4096], lo = 0;
   bool odd = false;
   while (running) {
      struct pollfd pfd = {.fd = 4, .events = POLLIN};
      int ret = poll(&pfd, 1, 100);
      if (ret < 0) {
         if (errno == EINTR) {
            continue;
         }
         break;
      }
      if (!ret) {
         continue;
      }
      if (pfd.revents & POLLIN) {
         ssize_t n = read(4, buf, sizeof(buf));
         if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
            continue;
         }
         if (n <= 0) {
            break;
         }
         for (ssize_t i = 0; i < n; i++) {
            if (!odd) {
               lo = buf[i];
               odd = true;
               continue;
            }
            int16_t v = (int16_t)((uint16_t)lo | ((uint16_t)buf[i] << 8));
            odd = false;
            sample(&c, v);
         }
      }
      if ((pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) && !(pfd.revents & POLLIN)) {
         break;
      }
   }
   end_letter(&c);
   emit(&c);
   return 0;
}
