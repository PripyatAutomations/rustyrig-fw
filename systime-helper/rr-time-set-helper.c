// SPDX-License-Identifier: GPL-2.0-only
/* One-shot WWV clock setter. Polkit authenticates before exec.
 * No command, environment or stdin is parsed while running as root. */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/capability.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <grp.h>

#define UNPRIVILEGED_ID 65534u
#define CAP_TIME_BIT (UINT32_C(1) << CAP_SYS_TIME)

/* Called before reading ANY request data. No NSS, paths, or UID lookups. */
static int shed_root(void) {
   if (geteuid() != 0 || prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) ||
       setgroups(0, NULL) ||
       setresgid(UNPRIVILEGED_ID, UNPRIVILEGED_ID, UNPRIVILEGED_ID) ||
       setresuid(UNPRIVILEGED_ID, UNPRIVILEGED_ID, UNPRIVILEGED_ID))
      return -1;

   struct __user_cap_header_struct hdr = {
      .version = _LINUX_CAPABILITY_VERSION_3
   };
   struct __user_cap_data_struct caps[2] = {{0}, {0}};
   caps[CAP_SYS_TIME / 32].permitted = CAP_TIME_BIT;
   caps[CAP_SYS_TIME / 32].effective = CAP_TIME_BIT;
   if (syscall(SYS_capset, &hdr, caps) ||
       prctl(PR_SET_KEEPCAPS, 0, 0, 0, 0) ||
       prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) ||
       prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
      return -1;

   return geteuid() == UNPRIVILEGED_ID && getegid() == UNPRIVILEGED_ID
          ? 0 : -1;
}

/* Exactly one short "SET <UTC-microseconds>\\n" record, no other commands. */
static int read_utc(uint64_t *micros) {
   struct pollfd pfd = {.fd = STDIN_FILENO, .events = POLLIN};
   if (poll(&pfd, 1, 240000) <= 0 || !(pfd.revents & POLLIN))
      return -1;

   char line[64];
   ssize_t n = read(STDIN_FILENO, line, sizeof(line));
   if (n < 7 || line[n - 1] != '\n' ||
       line[0] != 'S' || line[1] != 'E' ||
       line[2] != 'T' || line[3] != ' ')
      return -1;

   uint64_t value = 0;
   const uint64_t limit = UINT64_C(4102444800000000); /* 2100-01-01 UTC */
   for (ssize_t i = 4; i < n - 1; i++) {
      if (line[i] < '0' || line[i] > '9') return -1;
      unsigned digit = (unsigned)(line[i] - '0');
      if (value > (limit - digit) / 10) return -1;
      value = value * 10 + digit;
   }
   if (value < UINT64_C(946684800000000)) return -1; /* 2000-01-01 UTC */
   *micros = value;
   return 0;
}

int main(void) {
   /* Fail closed. Never inspect stdin or environment while privileged. */
   if (shed_root()) {
      (void)write(STDOUT_FILENO, "ERROR: privilege drop failed\n", 29);
      _exit(1);
   }
   puts("READY");
   fflush(stdout);

   uint64_t micros;
   if (read_utc(&micros)) {
      puts("ERROR: invalid or timed-out UTC observation");
      return 1;
   }

   struct timespec ts = {
      .tv_sec = (time_t)(micros / UINT64_C(1000000)),
      .tv_nsec = (long)((micros % UINT64_C(1000000)) * 1000)
   };
   if ((uint64_t)ts.tv_sec != micros / UINT64_C(1000000) ||
       clock_settime(CLOCK_REALTIME, &ts)) {
      printf("ERROR: clock_settime failed (errno=%d)\n", errno);
      return 1;
   }
   puts("OK");
   return 0;
}
