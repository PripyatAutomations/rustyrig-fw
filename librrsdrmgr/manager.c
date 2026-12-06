// SPDX-License-Identifier: GPL-2.0-only
#include "manager.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <time.h>

struct rr_sdr_session {
   int fd;
   rr_sdr_state state;
   bool previously_active, stats_pending;
   uint64_t deadline;
   rr_sdr_pcm_cb pcm;
   rr_sdr_reply_cb reply;
   void *user;
};
static uint64_t now_ms(void) {
   struct timespec t;
   if (clock_gettime(CLOCK_MONOTONIC, &t)) {
      return 0;
   }
   return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}
static bool fail(rr_sdr_session *s, const char *reason) {
   if (s->fd >= 0) {
      close(s->fd);
      s->fd = -1;
   }
   s->state = RR_SDR_FAILED;
   if (s->reply) {
      s->reply(s->user, reason);
   }
   return false;
}
rr_sdr_session *rr_sdr_connect(const char *path, rr_sdr_pcm_cb pcm, rr_sdr_reply_cb reply, void *user) {
   struct sockaddr_un addr = {.sun_family = AF_UNIX};
   if (!path || path[0] != '/' || strlen(path) >= sizeof(addr.sun_path)) {
      return NULL;
   }
   strcpy(addr.sun_path, path);
   int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
   if (fd < 0) {
      return NULL;
   }
   if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
      close(fd);
      return NULL;
   }
   rr_sdr_session *s = calloc(1, sizeof(*s));
   if (!s) {
      close(fd);
      return NULL;
   }
   s->fd = fd;
   s->state = RR_SDR_WAITING;
   s->deadline = now_ms() + 3000;
   s->pcm = pcm;
   s->reply = reply;
   s->user = user;
   return s;
}
void rr_sdr_close(rr_sdr_session *s) {
   if (!s) {
      return;
   }
   if (s->fd >= 0) {
      close(s->fd);
   }
   free(s);
}
rr_sdr_state rr_sdr_status(const rr_sdr_session *s) {
   return s ? s->state : RR_SDR_FAILED;
}
static bool send_command(rr_sdr_session *s, const char *command) {
   size_t len = strlen(command);
   ssize_t n = send(s->fd, command, len, MSG_DONTWAIT | MSG_NOSIGNAL);
   if (n == (ssize_t)len) {
      return true;
   }
   if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
      return false;
   }
   return fail(s, "R IPC ERROR");
}
bool rr_sdr_tune(rr_sdr_session *s, uint32_t hz, const char *mode) {
   if (!s || !mode || !hz || (strcmp(mode, "AM") && strcmp(mode, "NFM")) || (s->state != RR_SDR_READY && s->state != RR_SDR_ACTIVE) || s->stats_pending) {
      return false;
   }
   char command[64];
   snprintf(command, sizeof(command), "TUNE %u %s", hz, mode);
   if (!send_command(s, command)) {
      return false;
   }
   s->previously_active = s->state == RR_SDR_ACTIVE;
   s->state = RR_SDR_TUNING;
   s->deadline = now_ms() + 3000;
   return true;
}
bool rr_sdr_stats(rr_sdr_session *s) {
   if (!s || (s->state != RR_SDR_ACTIVE && s->state != RR_SDR_READY) || s->stats_pending) {
      return false;
   }
   if (!send_command(s, "STATS")) {
      return false;
   }
   s->stats_pending = true;
   s->deadline = now_ms() + 3000;
   return true;
}
bool rr_sdr_poll(rr_sdr_session *s, unsigned budget) {
   if (!s || s->state == RR_SDR_FAILED) {
      return false;
   }
   if (budget > 256) {
      budget = 256;
   }
   for (unsigned i = 0; i < budget; i++) {
      unsigned char packet[256];
      ssize_t n = recv(s->fd, packet, sizeof(packet) - 1, MSG_DONTWAIT | MSG_TRUNC);
      if (n < 0 && errno == EINTR) {
         continue;
      }
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
         break;
      }
      if (n <= 0 || (size_t)n >= sizeof(packet)) {
         return fail(s, "R DISCONNECTED");
      }
      if (packet[0] == 'P') {
         if (n < 3 || !(n & 1) || n > 113) {
            return fail(s, "R BAD PCM");
         }
         if (s->state == RR_SDR_ACTIVE && s->pcm) {
            int16_t pcm[56];
            size_t frames = (size_t)(n - 1) / 2;
            for (size_t j = 0; j < frames; j++) {
               uint16_t v = (uint16_t)packet[1 + 2 * j] | ((uint16_t)packet[2 + 2 * j] << 8);
               pcm[j] = (int16_t)v;
            }
            s->pcm(s->user, pcm, frames);
         }
         continue;
      }
      packet[n] = 0;
      const char *response = (const char *)packet;
      if (s->state == RR_SDR_WAITING && !strcmp(response, "R READY")) {
         s->state = RR_SDR_READY;
      } else if (s->state == RR_SDR_TUNING && !strcmp(response, "R OK")) {
         s->state = RR_SDR_ACTIVE;
      } else if (s->state == RR_SDR_TUNING && !strcmp(response, "R INVALID")) {
         s->state = s->previously_active ? RR_SDR_ACTIVE : RR_SDR_READY;
      } else if (s->stats_pending && !strncmp(response, "R drops=", 8)) {
         s->stats_pending = false;
      } else {
         return fail(s, response);
      }
      if (s->reply) {
         s->reply(s->user, response);
      }
   }
   if ((s->state == RR_SDR_WAITING || s->state == RR_SDR_TUNING || s->stats_pending) && now_ms() >= s->deadline) {
      return fail(s, "R TIMEOUT");
   }
   return true;
}
