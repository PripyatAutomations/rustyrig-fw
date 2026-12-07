// SPDX-License-Identifier: GPL-2.0-only
/* Narrow, one-shot privileged clock setter. Never accepts commands, paths,
 * shell text, or daemon requests. pkexec starts it on explicit user action. */
#define _GNU_SOURCE
#include <errno.h>
#include <grp.h>
#include <limits.h>
#include <linux/capability.h>
#include <pwd.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <inttypes.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* pkexec performs authentication and starts us as root. Drop back to the
 * requesting user BEFORE saying READY or accepting untrusted input, keeping
 * only CAP_SYS_TIME for the one clock_settime() call. This is deliberately
 * not a file capability: a setcap executable would bypass PolicyKit. */
static int enter_clock_only_mode(void) {
   const char *caller = getenv("PKEXEC_UID");
   if (!caller || !*caller || *caller == '-') return -1;
   errno = 0;
   char *end = NULL;
   unsigned long value = strtoul(caller, &end, 10);
   if (errno || end == caller || *end || value == 0 ||
       value > UINT_MAX || (uid_t)value != value) return -1;
   uid_t uid = (uid_t)value;
   struct passwd *user = getpwuid(uid);
   if (!user || user->pw_uid != uid || user->pw_gid == 0) return -1;
   gid_t gid = user->pw_gid;
   /* Read and validate the trusted pkexec-provided identity first. */
   unsetenv("PKEXEC_UID");
   if (prctl(PR_SET_KEEPCAPS, 1L, 0L, 0L, 0L) != 0 ||
       setgroups(0, NULL) != 0 ||
       setresgid(gid, gid, gid) != 0 ||
       setresuid(uid, uid, uid) != 0)
      return -1;
   struct __user_cap_header_struct header = {
      .version = _LINUX_CAPABILITY_VERSION_3, .pid = 0
   };
   struct __user_cap_data_struct caps[2] = {{0}, {0}};
   const unsigned word = CAP_SYS_TIME / 32;
   const uint32_t bit = UINT32_C(1) << (CAP_SYS_TIME % 32);
   caps[word].permitted = bit;
   caps[word].effective = bit;
   if (syscall(SYS_capset, &header, caps) != 0 ||
       prctl(PR_SET_KEEPCAPS, 0L, 0L, 0L, 0L) != 0 ||
       prctl(PR_SET_DUMPABLE, 0L, 0L, 0L, 0L) != 0 ||
       prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) != 0)
      return -1;
   if (geteuid() != uid || getegid() != gid) return -1;
   return 0;
}

int main(void) {
   if (geteuid() != 0 || enter_clock_only_mode() != 0) {
      fputs("ERROR: PolicyKit authorization or CAP_SYS_TIME privilege drop failed\n", stdout);
      return 1;
   }
   /* Only CAP_SYS_TIME remains. The authorization dialog has completed. */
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
