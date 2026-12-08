// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include "hamlib.transport.h"
#include "hamlib.ipc.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;
enum { HEADER = RR_HAMLIB_IPC_HEADER_SIZE, PACKET = HEADER + RR_HAMLIB_IPC_MAX_PAYLOAD };
static int64_t now_ms(void) {
   struct timespec ts;
   if (clock_gettime(CLOCK_MONOTONIC, &ts)) {
      return -1;
   }
   return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static bool send_frame(rr_hamlib_transport_t *t, uint16_t type, uint32_t seq, const void *payload, uint32_t length) {
   if (length > RR_HAMLIB_IPC_MAX_PAYLOAD || (length && !payload)) {
      return false;
   }
   uint8_t packet[PACKET];
   const rr_hamlib_ipc_header_t h = {.magic = RR_HAMLIB_IPC_MAGIC, .version = RR_HAMLIB_IPC_VERSION, .type = type, .sequence = seq, .payload_size = length};
   if (!rr_hamlib_ipc_encode(packet, sizeof(packet), &h)) {
      return false;
   }
   if (length) {
      memcpy(packet + HEADER, payload, length);
   }
   pthread_mutex_lock(&t->send_mutex);
   ssize_t sent = send(t->fd, packet, HEADER + length, MSG_NOSIGNAL | MSG_DONTWAIT);
   pthread_mutex_unlock(&t->send_mutex);
   return sent == (ssize_t)(HEADER + length);
}
/* Both the idle heartbeat thread and a synchronous exchange use the
 * same control socket. recv_mutex prevents either from consuming the
 * other's frames, while every received ping is acknowledged in-band.
 */
static int recv_one(rr_hamlib_transport_t *t, rr_hamlib_ipc_header_t *h, uint8_t *buffer, int timeout_ms) {
   struct pollfd pfd = {.fd = t->fd, .events = POLLIN};
   int rc;
   do {
      rc = poll(&pfd, 1, timeout_ms);
   } while (rc < 0 && errno == EINTR);
   if (rc == 0) {
      return 0;
   }
   if (rc < 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) || !(pfd.revents & POLLIN)) {
      return -1;
   }
   struct iovec iov = {.iov_base = buffer, .iov_len = PACKET};
   struct msghdr msg = {.msg_iov = &iov, .msg_iovlen = 1};
   ssize_t got = recvmsg(t->fd, &msg, MSG_DONTWAIT);
   if (got < 0 && (errno == EAGAIN || errno == EINTR)) {
      return 0;
   }
   if (got <= 0 || (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) || !rr_hamlib_ipc_decode(h, buffer, (size_t)got)) {
      return -1;
   }
   return 1;
}
static bool serve_ping(rr_hamlib_transport_t *t, const rr_hamlib_ipc_header_t *h) {
   return h->type == RR_HAMLIB_IPC_PING && h->sequence != 0 && h->payload_size == 0 && send_frame(t, RR_HAMLIB_IPC_PONG, h->sequence, NULL, 0);
}
static bool recv_frame(rr_hamlib_transport_t *t, rr_hamlib_ipc_header_t *h, uint8_t *buffer, int timeout_ms) {
   if (timeout_ms < 0 || timeout_ms > 30000) {
      return false;
   }
   const int64_t until = now_ms() + timeout_ms;
   for (;;) {
      int64_t remaining = until - now_ms();
      if (remaining < 0) {
         return false;
      }
      int rc = recv_one(t, h, buffer, (int)remaining);
      if (rc <= 0) {
         return false;
      }
      if (h->type != RR_HAMLIB_IPC_PING) {
         return true;
      }
      if (!serve_ping(t, h)) {
         return false;
      }
   }
}
static void *heartbeat_main(void *user) {
   rr_hamlib_transport_t *t = user;
   while (atomic_load(&t->running) && atomic_load(&t->connected)) {
      struct timespec pause = {.tv_sec = 0, .tv_nsec = 250000000L};
      nanosleep(&pause, NULL);
      if (!atomic_load(&t->running)) {
         break;
      }
      /* Heartbeats are transport-only; they never prove that the CAT
       * backend's control worker is responsive or authorize a TX lease.
       */
      if (!send_frame(t, RR_HAMLIB_IPC_HEARTBEAT, 0, NULL, 0)) {
         atomic_store(&t->connected, false);
         break;
      }
   }
   return NULL;
}
static void bounded_reap(pid_t pid) {
   if (pid <= 0) {
      return;
   }
   int status;
   for (int i = 0; i < 15; ++i) {
      pid_t got = waitpid(pid, &status, WNOHANG);
      if (got == pid || (got < 0 && errno == ECHILD)) {
         return;
      }
      struct timespec delay = {.tv_sec = 0, .tv_nsec = 100000000L};
      nanosleep(&delay, NULL);
   }
   kill(pid, SIGTERM);
   for (int i = 0; i < 10; ++i) {
      pid_t got = waitpid(pid, &status, WNOHANG);
      if (got == pid || (got < 0 && errno == ECHILD)) {
         return;
      }
      struct timespec delay = {.tv_sec = 0, .tv_nsec = 100000000L};
      nanosleep(&delay, NULL);
   }
   /* The child may be stuck inside a Hamlib call. SIGKILL cannot release
    * CAT PTT: this must be surfaced as unsafe/unknown by the caller.
    */
   fprintf(stderr, "rrhamlib: worker did not exit; SIGKILL cannot guarantee RF release\n");
   kill(pid, SIGKILL);
   while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
   }
}
bool rr_hamlib_transport_open(rr_hamlib_transport_t *t, const char *path, int model, const char *device, int baud, int timeout_ms) {
   if (!t || !path || path[0] != '/' || !device || !*device || model < 1 || baud < 1 || timeout_ms < 1 || timeout_ms > 5000) {
      return false;
   }
   memset(t, 0, sizeof(*t));
   t->fd = -1;
   if (pthread_mutex_init(&t->send_mutex, NULL)) {
      return false;
   }
   if (pthread_mutex_init(&t->recv_mutex, NULL)) {
      pthread_mutex_destroy(&t->send_mutex);
      return false;
   }
   atomic_init(&t->running, false);
   atomic_init(&t->connected, false);
   int sockets[2] = {-1, -1};
   posix_spawn_file_actions_t actions;
   if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sockets)) {
      goto fail;
   }
   if (posix_spawn_file_actions_init(&actions)) {
      goto fail;
   }
   /* Close the parent's end first: it can itself occupy fd 3. */
   int error = posix_spawn_file_actions_addclose(&actions, sockets[0]);
   if (!error && sockets[1] != 3) {
      error = posix_spawn_file_actions_adddup2(&actions, sockets[1], 3);
   }
   if (!error && sockets[1] != 3) {
      error = posix_spawn_file_actions_addclose(&actions, sockets[1]);
   }
   /* The child must not inherit server TLS sockets, databases, or radio FDs.
    * Actions run in order: first dup the private socket to fd 3, then close
    * every other inherited descriptor. Never silently drop this isolation.
    */
#if defined(__GLIBC__)
#if __GLIBC_PREREQ(2, 34)
   if (!error) {
      error = posix_spawn_file_actions_addclosefrom_np(&actions, 4);
   }
#else
   if (!error) {
      error = ENOTSUP;
   }
#endif
#else
   if (!error) {
      error = ENOTSUP;
   }
#endif
   if (error) {
      fprintf(stderr, "rrhamlib: cannot configure isolated child descriptors: %s\n", strerror(error));
      posix_spawn_file_actions_destroy(&actions);
      goto fail;
   }
   char parent_arg[32], model_arg[32], baud_arg[32], timeout_arg[32];
   snprintf(parent_arg, sizeof(parent_arg), "%ld", (long)getpid());
   snprintf(model_arg, sizeof(model_arg), "%d", model);
   snprintf(baud_arg, sizeof(baud_arg), "%d", baud);
   snprintf(timeout_arg, sizeof(timeout_arg), "%d", timeout_ms);
   char *const argv[] = {(char *)path,   (char *)"--parent", parent_arg, (char *)"--model",      model_arg,   (char *)"--device",
                         (char *)device, (char *)"--baud",   baud_arg,   (char *)"--timeout-ms", timeout_arg, NULL};
   int spawned = posix_spawn(&t->pid, path, &actions, NULL, argv, environ);
   posix_spawn_file_actions_destroy(&actions);
   close(sockets[1]);
   sockets[1] = -1;
   if (spawned) {
      fprintf(stderr, "rrhamlib: cannot execute %s: %s\n", path, strerror(spawned));
      goto fail;
   }
   fprintf(stderr, "rrhamlib: spawned worker pid=%ld path=%s model=%d device=%s\n", (long)t->pid, path, model, device);
   t->fd = sockets[0];
   sockets[0] = -1;
   uint8_t packet[PACKET];
   rr_hamlib_ipc_header_t hello;
   if (!recv_frame(t, &hello, packet, 7000)) {
      /* rrhamlib prints its own rig_open/PTT failure to stderr. Indicate
       * whether the worker exited or merely failed its startup deadline. */
      int status = 0;
      pid_t exited = waitpid(t->pid, &status, WNOHANG);
      if (exited == t->pid && WIFEXITED(status)) {
         fprintf(stderr,
                 "rrhamlib: worker pid=%ld exited before HELLO (status=%d); "
                 "check rig_open/PTT diagnostics above\n",
                 (long)t->pid, WEXITSTATUS(status));
         t->pid = 0;
      } else if (exited == t->pid && WIFSIGNALED(status)) {
         fprintf(stderr, "rrhamlib: worker pid=%ld terminated before HELLO (signal=%d)\n", (long)t->pid, WTERMSIG(status));
         t->pid = 0;
      } else {
         fprintf(stderr,
                 "rrhamlib: worker pid=%ld no HELLO within 7000ms "
                 "(model=%d device=%s); check CAT endpoint and PTT state\n",
                 (long)t->pid, model, device);
      }
      goto fail;
   }
   if (hello.type != RR_HAMLIB_IPC_HELLO || hello.sequence != 0 ||
       !rr_hamlib_caps_decode(&t->capabilities,packet+HEADER,hello.payload_size) ||
       !send_frame(t, RR_HAMLIB_IPC_HELLO_ACK, 0, NULL, 0)) {
      fprintf(stderr, "rrhamlib: worker pid=%ld invalid capability HELLO or failed acknowledgement\n", (long)t->pid);
      goto fail;
   }
   fprintf(stderr,"rrhamlib: worker capabilities model=%u %s %s vfos=0x%llx modes=0x%llx functions=0x%llx/0x%llx levels=0x%llx/0x%llx parameters=0x%llx/0x%llx\n",
           t->capabilities.model_id,t->capabilities.manufacturer,t->capabilities.model,
           (unsigned long long)t->capabilities.bits[0],
           (unsigned long long)t->capabilities.bits[1],
           (unsigned long long)t->capabilities.bits[2],
           (unsigned long long)t->capabilities.bits[3],
           (unsigned long long)t->capabilities.bits[4],
           (unsigned long long)t->capabilities.bits[5],
           (unsigned long long)t->capabilities.bits[6],
           (unsigned long long)t->capabilities.bits[7]);
   atomic_store(&t->running, true);
   atomic_store(&t->connected, true);
   if (pthread_create(&t->heartbeat, NULL, heartbeat_main, t)) {
      goto fail;
   }
   t->heartbeat_started = true;
   return true;
fail:
   if (sockets[0] >= 0) {
      close(sockets[0]);
   }
   if (sockets[1] >= 0) {
      close(sockets[1]);
   }
   rr_hamlib_transport_close(t);
   return false;
}
/* Called by the same backend.worker thread that performs CAT exchanges.
 * The heartbeat sender must NOT answer the child's watchdog challenges.
 */
bool rr_hamlib_transport_service(rr_hamlib_transport_t *t) {
   if (!rr_hamlib_transport_ready(t)) {
      return false;
   }
   pthread_mutex_lock(&t->recv_mutex);
   uint8_t packet[PACKET];
   rr_hamlib_ipc_header_t h;
   int rc = recv_one(t, &h, packet, 0);
   bool ok = rc >= 0 && (rc == 0 || serve_ping(t, &h));
   if (!ok) {
      if (rc < 0) {
         fprintf(stderr, "rrhamlib: IPC idle receive failed (disconnected or invalid frame)\n");
      } else {
         fprintf(stderr, "rrhamlib: unexpected idle IPC frame type=%u sequence=%u\n", (unsigned)h.type, (unsigned)h.sequence);
      }
   }
   pthread_mutex_unlock(&t->recv_mutex);
   if (!ok) {
      atomic_store(&t->connected, false);
   }
   return ok;
}
bool rr_hamlib_transport_ready(const rr_hamlib_transport_t *t) {
   return t && atomic_load(&t->running) && atomic_load(&t->connected);
}
bool rr_hamlib_transport_exchange(rr_hamlib_transport_t *t, uint16_t type, const void *payload, uint32_t length, uint16_t reply_type, void *reply,
                                  uint32_t *reply_length, uint32_t capacity, int timeout_ms) {
   if (!rr_hamlib_transport_ready(t) || !reply_length || capacity > RR_HAMLIB_IPC_MAX_PAYLOAD || (capacity && !reply)) {
      return false;
   }
   /* Server-side backend.worker serializes ordinary requests per rig;
    * recv_mutex additionally keeps the heartbeat responder off this reader.
    */
   pthread_mutex_lock(&t->recv_mutex);
   if (++t->sequence == 0) {
      ++t->sequence;
   }
   uint32_t seq = t->sequence;
   int64_t started = now_ms();
   bool sent = send_frame(t, type, seq, payload, length);
   uint8_t packet[PACKET];
   rr_hamlib_ipc_header_t h = {0};
   bool received = sent && recv_frame(t, &h, packet, timeout_ms);
   bool ok = received && h.type == reply_type && h.sequence == seq && h.payload_size <= capacity;
   if (ok) {
      if (h.payload_size) {
         memcpy(reply, packet + HEADER, h.payload_size);
      }
      *reply_length = h.payload_size;
   } else {
      unsigned op = 0, vfo = 0;
      if (type == RR_HAMLIB_IPC_REQUEST && length == RR_HAMLIB_IPC_COMMAND_SIZE && payload) {
         op = ((const uint8_t *)payload)[0];
         vfo = ((const uint8_t *)payload)[1];
      }
      int64_t elapsed = now_ms() - started;
      const char *reason = !sent ? "send-failed" : !received ? "timeout-or-disconnect" : "unexpected-reply";
      fprintf(stderr,
              "rrhamlib: IPC request failed (request-type=%u op=%u "
              "vfo=%u seq=%u expected-reply=%u got-reply=%u got-seq=%u "
              "elapsed-ms=%lld timeout-ms=%d reason=%s); worker state UNKNOWN\n",
              (unsigned)type, op, vfo, (unsigned)seq, (unsigned)reply_type, (unsigned)h.type, (unsigned)h.sequence, (long long)elapsed, timeout_ms, reason);
   }
   pthread_mutex_unlock(&t->recv_mutex);
   if (!ok) {
      atomic_store(&t->connected, false);
   }
   return ok;
}
void rr_hamlib_transport_close(rr_hamlib_transport_t *t) {
   if (!t) {
      return;
   }
   atomic_store(&t->running, false);
   if (t->heartbeat_started) {
      pthread_join(t->heartbeat, NULL);
      t->heartbeat_started = false;
   }
   if (t->fd >= 0) {
      close(t->fd);
      t->fd = -1;
   }
   if (t->pid > 0) {
      bounded_reap(t->pid);
      t->pid = 0;
   }
   atomic_store(&t->connected, false);
   pthread_mutex_destroy(&t->recv_mutex);
   pthread_mutex_destroy(&t->send_mutex);
}
