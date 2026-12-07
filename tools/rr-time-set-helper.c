// SPDX-License-Identifier: GPL-2.0-only
/* Narrow, one-shot privileged clock setter. Never accepts commands, paths,
 * shell text, or daemon requests. pkexec starts it on explicit user action. */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

int main(void) {
   if (geteuid() != 0) {
      fputs("ERROR: root authorization required\n", stdout);
      return 1;
   }
   /* The authorization dialog has completed before READY is emitted. */
   puts("READY");
   fflush(stdout);
   struct pollfd fd = {.fd = STDIN_FILENO, .events = POLLIN};
   if (poll(&fd, 1, 240000) <= 0 || !(fd.revents & POLLIN)) {
      fputs("ERROR: authorization expired without a radio-time observation\n", stdout);
      return 1;
   }
   char line[96];
   if (!fgets(line, sizeof(line), stdin)) {
      fputs("ERROR: no time observation received\n", stdout);
      return 1;
   }
   int64_t micros = 0;
   int n = 0;
   if (sscanf(line, "SET %" SCNd64 " %n", &micros, &n) != 1 || n <= 0 ||
       (line[n] != '\n' && line[n] != '\0') ||
       micros < INT64_C(946684800000000) || micros > INT64_C(4102444800000000)) {
      fputs("ERROR: invalid UTC timestamp\n", stdout);
      return 1;
   }
   struct timespec ts = {.tv_sec = (time_t)(micros / INT64_C(1000000)),
                         .tv_nsec = (long)((micros % INT64_C(1000000)) * 1000)};
   if (clock_settime(CLOCK_REALTIME, &ts) != 0) {
      printf("ERROR: clock_settime failed (errno=%d)\n", errno);
      return 1;
   }
   puts("OK");
   return 0;
}
