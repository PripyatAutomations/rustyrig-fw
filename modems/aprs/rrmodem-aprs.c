// SPDX-License-Identifier: GPL-2.0-only
/* APRS/AX.25 receive-only bridge to the external Dire Wolf TNC.
 * FD 4: mono S16LE RX PCM: 16 kHz at 300/1200 baud, native
 *       44.1/48 kHz at 9600 baud. Never a transmit endpoint.
 * FD 1: bounded decoded text events from Dire Wolf stdout.
 * The modem remains a separate process and never owns a rig PTT lease.
 * 9600 requires a genuine high-rate PCM tap, not invented upsampled data. */
#define _XOPEN_SOURCE 600
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <termios.h>
#include <sys/stat.h>
#include "kiss.h"

#define RATE_IN 16000u
#define RATE_OUT 48000u
#define TAPS 33u
#define BUFFER_SIZE 65536u
static volatile sig_atomic_t running = 1;
static void handle_signal(int sig) {
   (void)sig;
   running = 0;
}
static int nonblock(int fd) {
   int flags = fcntl(fd, F_GETFL);
   return flags < 0 ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}
static double sinc(double x) {
   if (fabs(x) < 1e-12) {
      return 1.;
   }
   const double pi = 3.14159265358979323846;
   return sin(pi * x) / (pi * x);
}
typedef struct {
   double coeff[3][TAPS], history[TAPS];
   unsigned head;
} interpolator;
static void interpolation_init(interpolator *i) {
   const double pi = 3.14159265358979323846;
   for (unsigned phase = 0; phase < 3; phase++) {
      double total = 0;
      for (unsigned k = 0; k < TAPS; k++) {
         const double x = (double)k - 16. + (double)phase / 3.;
         const double window = .42 - .5 * cos(2 * pi * k / (TAPS - 1)) + .08 * cos(4 * pi * k / (TAPS - 1));
         i->coeff[phase][k] = sinc(x) * window;
         total += i->coeff[phase][k];
      }
      for (unsigned k = 0; k < TAPS; k++) {
         i->coeff[phase][k] /= total;
      }
   }
}
static void interpolate(interpolator *i, int16_t sample, uint8_t output[6]) {
   i->head = (i->head + 1) % TAPS;
   i->history[i->head] = (double)sample;
   for (unsigned phase = 0; phase < 3; phase++) {
      double value = 0;
      for (unsigned k = 0; k < TAPS; k++) {
         value += i->history[(i->head + TAPS - k) % TAPS] * i->coeff[phase][k];
      }
      if (value > 32767) {
         value = 32767;
      }
      if (value < -32768) {
         value = -32768;
      }
      int16_t pcm = (int16_t)lrint(value);
      output[phase * 2] = (uint8_t)pcm;
      output[phase * 2 + 1] = (uint8_t)((uint16_t)pcm >> 8);
   }
}
/* A per-worker PTY is private to Dire Wolf and its controlling
 * RustyRig worker. No externally listening TCP KISS/AGW ports exist. */
static int kiss_pty_open(char *name, size_t capacity) {
   int master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
   if (master < 0) {
      return -1;
   }
   if (grantpt(master) || unlockpt(master) || fcntl(master, F_SETFD, FD_CLOEXEC) < 0) {
      close(master);
      return -1;
   }
   const char *slave = ptsname(master);
   if (!slave || strlen(slave) >= capacity) {
      close(master);
      return -1;
   }
   snprintf(name, capacity, "%s", slave);
   /* grantpt generally allows group tty access. Restrict this worker's
    * private KISS endpoint to its own uid before Dire Wolf opens it. */
   if (chmod(name, S_IRUSR | S_IWUSR)) {
      close(master);
      return -1;
   }
   int fd = open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
   if (fd < 0) {
      close(master);
      return -1;
   }
   struct termios tio;
   int ok = tcgetattr(fd, &tio);
   if (!ok) {
      tio.c_iflag = 0;
      tio.c_oflag = 0;
      tio.c_lflag = 0;
      tio.c_cflag = (tio.c_cflag & ~CSIZE) | CS8 | CREAD | CLOCAL;
      tio.c_cc[VMIN] = 1;
      tio.c_cc[VTIME] = 0;
      ok = tcsetattr(fd, TCSANOW, &tio);
   }
   close(fd);
   if (ok) {
      close(master);
      return -1;
   }
   return master;
}
typedef struct {
   unsigned passed;
} kiss_relay_t;
static void kiss_relay_frame(void *ctx, uint8_t command, const uint8_t *frame, size_t len) {
   kiss_relay_t *relay = ctx;
   /* RX-only. The port is not allowed to pass KISS parameter commands
    * or transmitter controls to remote serial/packet clients. */
   if (command != 0 || !len) {
      return;
   }
   uint8_t wire[2 * RR_APRS_KISS_MAX_FRAME + 4];
   size_t n = rr_aprs_kiss_encode(0, frame, len, wire, sizeof(wire));
   if (!n) {
      return;
   }
   size_t offset = 0;
   while (offset < n) {
      ssize_t sent = write(STDOUT_FILENO, wire + offset, n - offset);
      if (sent > 0) {
         offset += (size_t)sent;
         continue;
      }
      if (sent < 0 && errno == EINTR) {
         continue;
      }
      return;
   }
   relay->passed++;
}
static int launch(const char *const argv[], int *pcm_fd, int *text_fd, pid_t *pid) {
   int to_child[2], from_child[2];
   if (pipe(to_child)) {
      return -1;
   }
   if (pipe(from_child)) {
      close(to_child[0]);
      close(to_child[1]);
      return -1;
   }
   pid_t child = fork();
   if (child < 0) {
      close(to_child[0]);
      close(to_child[1]);
      close(from_child[0]);
      close(from_child[1]);
      return -1;
   }
   if (child == 0) {
      dup2(to_child[0], STDIN_FILENO);
      dup2(from_child[1], STDOUT_FILENO);
      close(to_child[0]);
      close(to_child[1]);
      close(from_child[0]);
      close(from_child[1]);
      close(4); /* never leak the parent's raw radio PCM into Dire Wolf */
      /* POSIX execvp declares a writable argv vector but does not modify
       * its strings. Keep our command definition const-correct; cast only
       * at this required API boundary. */
      execvp(argv[0], (char *const *)argv);
      _exit(127);
   }
   close(to_child[0]);
   close(from_child[1]);
   *pcm_fd = to_child[1];
   *text_fd = from_child[0];
   *pid = child;
   if (nonblock(*pcm_fd) || nonblock(*text_fd) || nonblock(4)) {
      return -1;
   }
   return 0;
}
static void publish_line(const char *s, size_t n) {
   if (!n) {
      return;
   }
   char line[512];
   size_t j = 0;
   for (size_t i = 0; i < n && j < sizeof(line) - 2; i++) {
      unsigned char c = (unsigned char)s[i];
      if (c == '\r' || c == 27) {
         continue;
      }
      if (c >= 32 || c == '\t') {
         line[j++] = (char)c;
      }
   }
   if (j) {
      line[j++] = '\n';
      size_t written = 0;
      while (written < j) {
         ssize_t n = write(STDOUT_FILENO, line + written, j - written);
         if (n > 0) {
            written += (size_t)n;
            continue;
         }
         if (n < 0 && errno == EINTR) {
            continue;
         }
         break; /* closed decoder pipe; never spin on a dead reader */
      }
   }
}
int main(int argc, char **argv) {
   bool kiss_mode = argc >= 3 && !strcmp(argv[argc - 1], "kiss");
   const int effective_argc = argc - (kiss_mode ? 1 : 0);
   if ((effective_argc != 2 && effective_argc != 3) || (strcmp(argv[1], "300") && strcmp(argv[1], "1200") && strcmp(argv[1], "9600"))) {
      fprintf(stderr, "Usage: rrmodem-aprs 300|1200|9600 [44100|48000] [kiss]\n");
      return 2;
   }
   const bool hq = !strcmp(argv[1], "9600");
   if ((hq && (effective_argc != 3 || (strcmp(argv[2], "44100") && strcmp(argv[2], "48000")))) || (!hq && effective_argc != 2)) {
      fprintf(stderr, "9600 requires an explicit native HQ PCM rate (44100 or 48000)\n");
      return 2;
   }
   /* The explicit source rate is a protocol contract: high-rate samples
    * arrive directly at FD4, without passing through the 16k hub. */
   const char *rate = hq ? argv[2] : "48000";
   /* Default Dire Wolf launches TCP AGW/KISS listeners. A decoder-only
    * RustyRig worker must never silently expose a network TNC, digipeater,
    * or beacon service. Use a private restrictive config each run. */
   char config_path[] = "/tmp/rrmodem-aprs-XXXXXX";
   int config_fd = mkstemp(config_path);
   if (config_fd < 0) {
      perror("rrmodem-aprs: secure config");
      return 1;
   }
   char slave_path[128] = "";
   int kiss_fd = -1;
   if (kiss_mode) {
      kiss_fd = kiss_pty_open(slave_path, sizeof(slave_path));
      if (kiss_fd < 0) {
         perror("rrmodem-aprs: private KISS PTY");
         close(config_fd);
         unlink(config_path);
         return 1;
      }
   }
   char config[512];
   int config_size = snprintf(config, sizeof(config), "ADEVICE stdin null\nAGWPORT 0\nKISSPORT 0\n");
   if (kiss_mode) {
      config_size = snprintf(config, sizeof(config),
                             "ADEVICE stdin null\nAGWPORT 0\nKISSPORT 0\n"
                             "SERIALKISS %s 115200\n",
                             slave_path);
   }
   if (config_size < 0 || (size_t)config_size >= sizeof(config)) {
      if (kiss_fd >= 0) {
         close(kiss_fd);
      }
      close(config_fd);
      unlink(config_path);
      return 1;
   }
   size_t written = 0;
   while (written < (size_t)config_size) {
      ssize_t n = write(config_fd, config + written, (size_t)config_size - written);
      if (n > 0) {
         written += (size_t)n;
      } else if (n < 0 && errno == EINTR) {
         continue;
      } else {
         break;
      }
   }
   close(config_fd);
   if (written != (size_t)config_size) {
      if (kiss_fd >= 0) {
         close(kiss_fd);
      }
      unlink(config_path);
      return 1;
   }
   const char *child_argv[] = {"direwolf", "-c", config_path, "-t", "0", "-n", "1", "-r", rate, "-b", "16", "-B", argv[1], "-", NULL};
   signal(SIGTERM, handle_signal);
   signal(SIGINT, handle_signal);
   signal(SIGPIPE, SIG_IGN);
   int pcm_fd = -1, text_fd = -1;
   pid_t child = -1;
   if (launch(child_argv, &pcm_fd, &text_fd, &child)) {
      perror("rrmodem-aprs: Dire Wolf launch");
      if (kiss_fd >= 0) {
         close(kiss_fd);
      }
      unlink(config_path);
      return 1;
   }
   rr_aprs_kiss_decoder_t kiss_decoder = {0};
   kiss_relay_t kiss_relay = {0};
   interpolator interp = {0};
   interpolation_init(&interp);
   uint8_t pending[BUFFER_SIZE];
   size_t used = 0;
   char text[512];
   size_t text_used = 0;
   /* 20ms at 48kHz is 1920 bytes: never truncate a seqpacket FD4
    * frame or discard an audio segment during high-rate capture. */
   uint8_t input[4096], odd_byte = 0;
   bool have_odd = false;
   bool input_eof = false, serial_eof = false;
   unsigned drain_ticks = 0;
   int child_status = 0;
   while (running) {
      struct pollfd fds[5] = {{input_eof ? -1 : 4, input_eof ? 0 : POLLIN, 0},
                              {text_fd, POLLIN, 0},
                              {pcm_fd, used ? POLLOUT : 0, 0},
                              {kiss_mode ? kiss_fd : -1, kiss_mode ? POLLIN : 0, 0},
                              {kiss_mode && !serial_eof ? STDIN_FILENO : -1, kiss_mode && !serial_eof ? POLLIN : 0, 0}};
      int rc = poll(fds, 5, 100);
      if (rc < 0) {
         if (errno == EINTR) {
            continue;
         }
         break;
      }
      if (kiss_mode && (fds[3].revents & POLLIN)) {
         uint8_t data[2048];
         ssize_t n = read(kiss_fd, data, sizeof(data));
         if (n > 0) {
            rr_aprs_kiss_feed(&kiss_decoder, data, (size_t)n, kiss_relay_frame, &kiss_relay);
         }
      }
      if (kiss_mode && (fds[4].revents & POLLIN)) {
         /* This RX-only worker never forwards incoming KISS frames to
          * Dire Wolf or keys a transmitter. Drain to avoid backpressure. */
         uint8_t rejected[1024];
         ssize_t rejected_bytes = read(STDIN_FILENO, rejected, sizeof(rejected));
         if (rejected_bytes == 0) {
            serial_eof = true;
         }
      }
      if (fds[0].revents & (POLLERR | POLLNVAL)) {
         break;
      }
      if (fds[1].revents & (POLLERR | POLLNVAL)) {
         break;
      }
      if (fds[0].revents & POLLIN) {
         ssize_t n = read(4, input, sizeof(input));
         if (n == 0) {
            input_eof = true;
         }
         if (n > 0) {
            for (ssize_t k = 0; k < n; k++) {
               if (!have_odd) {
                  odd_byte = input[k];
                  have_odd = true;
                  continue;
               }
               int16_t sample = (int16_t)((uint16_t)odd_byte | (uint16_t)input[k] << 8);
               have_odd = false;
               const size_t need = hq ? 2u : 6u;
               if (used + need > sizeof(pending)) {
                  /* Explicitly drop overload rather than blocking capture. */
                  continue;
               }
               if (hq) {
                  pending[used++] = odd_byte;
                  pending[used++] = input[k];
               } else {
                  interpolate(&interp, sample, pending + used);
                  used += 6;
               }
            }
         }
      }
      if ((fds[0].revents & POLLHUP) && !(fds[0].revents & POLLIN)) {
         input_eof = true;
      }
      if ((fds[2].revents & POLLOUT) && used) {
         ssize_t n = write(pcm_fd, pending, used);
         if (n > 0) {
            memmove(pending, pending + n, used - (size_t)n);
            used -= (size_t)n;
         } else if (n < 0 && errno != EAGAIN && errno != EINTR) {
            break;
         }
      }
      if (input_eof && !used && pcm_fd >= 0) {
         close(pcm_fd);
         pcm_fd = -1;
      }
      if (fds[1].revents & POLLIN) {
         char raw[1024];
         ssize_t n = read(text_fd, raw, sizeof(raw));
         if (n <= 0) {
            break;
         }
         for (ssize_t k = 0; k < n; k++) {
            if (raw[k] == '\n') {
               if (!kiss_mode) {
                  publish_line(text, text_used);
               }
               text_used = 0;
            } else if (text_used < sizeof(text) - 1) {
               text[text_used++] = raw[k];
            }
         }
      }
      if ((fds[1].revents & POLLHUP) && !(fds[1].revents & POLLIN)) {
         break;
      }
      pid_t done = waitpid(child, &child_status, WNOHANG);
      if (done == child) {
         child = -1;
         break;
      }
      /* Allow Dire Wolf to flush decoded output after the last audio
       * samples, but never hang on shutdown or a wedged child. */
      if (input_eof && ++drain_ticks > 40) {
         break;
      }
   }
   if (text_used && !kiss_mode) {
      publish_line(text, text_used);
   }
   if (pcm_fd >= 0) {
      close(pcm_fd);
   }
   close(text_fd);
   if (kiss_fd >= 0) {
      close(kiss_fd);
   }
   if (child > 0) {
      /* A dead child can be observed as POLLHUP before waitpid(). Reap
       * and inspect its actual status instead of masking startup failure. */
      kill(child, SIGTERM);
      if (waitpid(child, &child_status, 0) < 0) {
         child_status = 0;
      }
   }
   unlink(config_path);
   if (WIFEXITED(child_status) && WEXITSTATUS(child_status) != 0) {
      fprintf(stderr, "rrmodem-aprs: Dire Wolf exited with status %d\n", WEXITSTATUS(child_status));
      return 1;
   }
   return 0;
}
