// SPDX-License-Identifier: GPL-2.0-only
/*
 * rrhamlib: private per-radio Hamlib process.
 * Experimental TX requires an explicitly renewed worker-owned lease.
 * Do not run alongside another CAT owner. A physical safety interlock is
 * necessary for a guaranteed release if Hamlib or the radio becomes stuck.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdatomic.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <hamlib/rig.h>
#include "hamlib.ipc.h"

enum { WORKER_FD = 3, MAX_PACKET = RR_HAMLIB_IPC_HEADER_SIZE + RR_HAMLIB_IPC_MAX_PAYLOAD };
static volatile sig_atomic_t quitting;
static void stop_signal(int sig) {
   (void)sig;
   quitting = 1;
}
static int64_t monotonic_ms(void) {
   struct timespec now;
   if (clock_gettime(CLOCK_MONOTONIC, &now)) {
      return -1;
   }
   return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
static int send_packet(int fd, uint16_t type, uint32_t sequence, const uint8_t *payload, uint32_t len) {
   if (len > RR_HAMLIB_IPC_MAX_PAYLOAD) {
      return -1;
   }
   uint8_t packet[MAX_PACKET];
   rr_hamlib_ipc_header_t h = {.magic = RR_HAMLIB_IPC_MAGIC, .version = RR_HAMLIB_IPC_VERSION, .type = type, .sequence = sequence, .payload_size = len};
   if (!rr_hamlib_ipc_encode(packet, sizeof(packet), &h)) {
      return -1;
   }
   if (len && payload) {
      memcpy(packet + RR_HAMLIB_IPC_HEADER_SIZE, payload, len);
   }
   ssize_t sent = send(fd, packet, RR_HAMLIB_IPC_HEADER_SIZE + len, MSG_NOSIGNAL | MSG_DONTWAIT);
   return sent == (ssize_t)(RR_HAMLIB_IPC_HEADER_SIZE + len) ? 0 : -1;
}
static int receive_packet(int fd, rr_hamlib_ipc_header_t *h, uint8_t *packet, size_t cap) {
   struct iovec iov = {.iov_base = packet, .iov_len = cap};
   struct msghdr msg = {.msg_iov = &iov, .msg_iovlen = 1};
   ssize_t got = recvmsg(fd, &msg, MSG_DONTWAIT);
   if (got <= 0 || (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC))) {
      return -1;
   }
   if (!rr_hamlib_ipc_decode(h, packet, (size_t)got)) {
      return -1;
   }
   return 0;
}
static int ptt_release_verified(RIG *rig) {
   if (rig_set_ptt(rig, RIG_VFO_CURR, RIG_PTT_OFF) != RIG_OK) {
      return -1;
   }
   ptt_t state = RIG_PTT_ON;
   if (rig_get_ptt(rig, RIG_VFO_CURR, &state) != RIG_OK || state != RIG_PTT_OFF) {
      return -1;
   }
   return 0;
}
static vfo_t physical_vfo(uint8_t index) {
   return index == 0 ? RIG_VFO_A : index == 1 ? RIG_VFO_B : RIG_VFO_NONE;
}
static rmode_t physical_mode(uint32_t mode) {
   switch (mode) {
      case RR_HAMLIB_MODE_CW:
         return RIG_MODE_CW;
      case RR_HAMLIB_MODE_AM:
         return RIG_MODE_AM;
      case RR_HAMLIB_MODE_LSB:
         return RIG_MODE_LSB;
      case RR_HAMLIB_MODE_USB:
         return RIG_MODE_USB;
      case RR_HAMLIB_MODE_FM:
         return RIG_MODE_FM;
      case RR_HAMLIB_MODE_PKTUSB:
         return RIG_MODE_PKTUSB;
      case RR_HAMLIB_MODE_PKTLSB:
         return RIG_MODE_PKTLSB;
      default:
         return RIG_MODE_NONE;
   }
}
static uint32_t wire_mode(rmode_t mode) {
   if (mode == RIG_MODE_CW) {
      return RR_HAMLIB_MODE_CW;
   }
   if (mode == RIG_MODE_AM) {
      return RR_HAMLIB_MODE_AM;
   }
   if (mode == RIG_MODE_LSB) {
      return RR_HAMLIB_MODE_LSB;
   }
   if (mode == RIG_MODE_USB) {
      return RR_HAMLIB_MODE_USB;
   }
   if (mode == RIG_MODE_FM) {
      return RR_HAMLIB_MODE_FM;
   }
   if (mode == RIG_MODE_PKTUSB) {
      return RR_HAMLIB_MODE_PKTUSB;
   }
   if (mode == RIG_MODE_PKTLSB) {
      return RR_HAMLIB_MODE_PKTLSB;
   }
   return RR_HAMLIB_MODE_NONE;
}
/* A CAT call may block the IPC loop. A separate thread owns lease expiry;
 * ordinary heartbeats NEVER renew transmit authorization. Hamlib itself
 * serializes access to its RIG handle, so a blocked driver may also delay
 * the release attempt. A hardware interlock is needed for a hard guarantee.
 */
enum { TX_LEASE_MS = 1500, PING_INTERVAL_MS = 250, PING_TIMEOUT_MS = 1000 };
typedef struct {
   RIG *rig;
   int fd;
   atomic_llong expires_ms;
   atomic_llong last_pong_ms;
   atomic_uint awaiting_ping;
   atomic_bool control_active;
   atomic_bool fault;
   atomic_bool stopping;
} tx_watchdog_t;
static void *tx_watchdog_main(void *arg) {
   tx_watchdog_t *watch = arg;
   int64_t last_ping_ms = 0;
   uint32_t sequence = 0;
   while (!atomic_load(&watch->stopping)) {
      int64_t now = monotonic_ms();
      if (atomic_load(&watch->control_active)) {
         /* A PONG must come from the normal rrserver control reader. */
         if (now < 0 || now - atomic_load(&watch->last_pong_ms) > PING_TIMEOUT_MS) {
            if (!atomic_exchange(&watch->fault, true)) {
               fprintf(stderr, "rrhamlib: rrserver control ping timed out; PTT OFF requested\n");
            }
            atomic_store(&watch->expires_ms, 0);
         } else if (!atomic_load(&watch->awaiting_ping) && now - last_ping_ms >= PING_INTERVAL_MS) {
            if (++sequence == 0) {
               ++sequence;
            }
            atomic_store(&watch->awaiting_ping, sequence);
            last_ping_ms = now;
            if (send_packet(watch->fd, RR_HAMLIB_IPC_PING, sequence, NULL, 0)) {
               atomic_store(&watch->fault, true);
               atomic_store(&watch->expires_ms, 0);
               fprintf(stderr, "rrhamlib: cannot ping rrserver; PTT OFF requested\n");
            }
         }
      }
      int64_t deadline = atomic_load(&watch->expires_ms);
      if (deadline > 0 && now >= deadline) {
         if (!atomic_exchange(&watch->fault, true)) {
            fprintf(stderr, "rrhamlib: TX lease expired; forcing PTT OFF\n");
         }
         atomic_store(&watch->expires_ms, 0);
      }
      /* A CAT failure can prevent physical dekey even if watchdog runs. */
      if (atomic_load(&watch->fault) && ptt_release_verified(watch->rig)) {
         fprintf(stderr, "rrhamlib: watchdog PTT release UNCONFIRMED\n");
      }
      struct timespec pause = {.tv_sec = 0, .tv_nsec = 100000000L};
      nanosleep(&pause, NULL);
   }
   return NULL;
}
/* All Hamlib operations execute in this child. A nonzero status means the
 * server must not infer any success or confirmed RX/TX hardware state. */
static void execute_command(RIG *rig, tx_watchdog_t *watch, const uint8_t *command, uint8_t *reply) {
   memset(reply, 0, RR_HAMLIB_IPC_RESULT_SIZE);
   reply[0] = 1;
   uint8_t operation = command[0], index = command[1];
   vfo_t vfo = physical_vfo(index);
   uint32_t requested = rr_hamlib_ipc_get32(command + 4);
   if (vfo == RIG_VFO_NONE || command[2] || command[3] || rr_hamlib_ipc_get32(command + 8) != 0) {
      return;
   }
   int rc = -RIG_EINVAL;
   /* Physical CAT state is authoritative. Never change a VFO or controls
    * while transmitting, including external/manual PTT not initiated here.
    */
   if (operation != RR_HAMLIB_OP_POLL) {
      ptt_t keyed = RIG_PTT_ON;
      if (rig_get_ptt(rig, RIG_VFO_CURR, &keyed) != RIG_OK || keyed != RIG_PTT_OFF) {
         return;
      }
      /* Prevent a misdirected write if Hamlib cannot actually address the
       * selected logical VFO. Never reinterpret ENAVAIL as permission to
       * write to the currently active bank.
       */
      if (operation != RR_HAMLIB_OP_SWAP) {
         int selected = rig_set_vfo(rig, vfo);
         if (selected != RIG_OK) {
            vfo_t active = RIG_VFO_NONE;
            if (rig_get_vfo(rig, &active) != RIG_OK || active != vfo) {
               return;
            }
         }
      }
   }
   switch (operation) {
      case RR_HAMLIB_OP_POLL: {
         /* Capability is verified per VFO, per isolated CAT session. Cache
          * explicit ENAVAIL only; a transport fault must still retire worker. */
         static uint32_t unsupported_vfos;
         if (unsupported_vfos & (UINT32_C(1) << index)) {
            reply[0] = 2; /* unsupported, not a CAT transport fault */
            return;
         }
         freq_t freq = 0;
         rmode_t mode = RIG_MODE_NONE;
         pbwidth_t width = 0;
         rc = rig_get_freq(rig, vfo, &freq);
         if (rc == -RIG_ENAVAIL) {
            unsupported_vfos |= UINT32_C(1) << index;
            fprintf(stderr,"rrhamlib: VFO %c frequency unsupported by Hamlib; disabling for this CAT session\n",'A'+index);
            reply[0] = 2;
            return;
         }
         if (rc != RIG_OK || freq < 0 || freq > UINT32_MAX) {
            fprintf(stderr, "rrhamlib: poll VFO %c frequency failed: %s (Hz=%.0f)\n", 'A'+index, rigerror(rc), (double)freq);
            return;
         }
         rc = rig_get_mode(rig, vfo, &mode, &width);
         if (rc == -RIG_ENAVAIL) {
            unsupported_vfos |= UINT32_C(1) << index;
            fprintf(stderr,"rrhamlib: VFO %c mode unsupported by Hamlib; disabling for this CAT session\n",'A'+index);
            reply[0] = 2;
            return;
         }
         if (rc != RIG_OK) {
            fprintf(stderr, "rrhamlib: poll VFO %c mode failed: %s\n", 'A'+index, rigerror(rc));
            return;
         }
         ptt_t ptt = RIG_PTT_ON;
         rc = rig_get_ptt(rig, vfo, &ptt);
         if (rc == -RIG_ENAVAIL) {
            /* Some rigctld backends expose the RX VFO but cannot report
             * per-VFO PTT. Keep RX state, never imply that PTT is OFF. */
            static uint32_t reported_ptt_unavailable;
            if (!(reported_ptt_unavailable & (UINT32_C(1) << index))) {
               fprintf(stderr,"rrhamlib: VFO %c PTT readback unavailable; RX state remains live, TX state UNKNOWN\n",'A'+index);
               reported_ptt_unavailable |= UINT32_C(1) << index;
            }
            reply[0] = 3;
         } else if (rc != RIG_OK) {
            fprintf(stderr, "rrhamlib: poll VFO %c PTT failed: %s\n", index == 0 ? 'A' : 'B', rigerror(rc));
            return;
         }
         rr_hamlib_ipc_put32(reply + 4, (uint32_t)freq);
         rr_hamlib_ipc_put32(reply + 8, wire_mode(mode));
         rr_hamlib_ipc_put32(reply + 12, width > 0 && (uint64_t)width <= UINT32_MAX ? (uint32_t)width : 0);
         reply[1] = rc == RIG_OK && ptt == RIG_PTT_OFF ? 0 : 1;
         break;
      }
      case RR_HAMLIB_OP_PTT_ON: {
         /* The command is valid only while its independent lease is live.
          * The parent must obtain a fresh lease before issuing PTT_ON.
          */
         int64_t expiry = atomic_load(&watch->expires_ms);
         if (requested != 0 || atomic_load(&watch->fault) || !atomic_load(&watch->control_active) ||
             monotonic_ms() - atomic_load(&watch->last_pong_ms) > PING_TIMEOUT_MS || expiry <= monotonic_ms()) {
            return;
         }
         ptt_t state = RIG_PTT_ON;
         if (rig_get_ptt(rig, vfo, &state) != RIG_OK || state != RIG_PTT_OFF) {
            return;
         }
         rc = rig_set_ptt(rig, vfo, RIG_PTT_ON);
         if (rc != RIG_OK) {
            return;
         }
         state = RIG_PTT_OFF;
         rc = rig_get_ptt(rig, vfo, &state);
         if (rc != RIG_OK || state != RIG_PTT_ON) {
            (void)rig_set_ptt(rig, vfo, RIG_PTT_OFF);
            atomic_store(&watch->fault, true);
            return;
         }
         if (atomic_load(&watch->fault) || atomic_load(&watch->expires_ms) <= monotonic_ms()) {
            atomic_store(&watch->fault, true);
            (void)ptt_release_verified(rig);
            return;
         }
         break;
      }
      case RR_HAMLIB_OP_FREQ_SET:
         rc = rig_set_freq(rig, vfo, (freq_t)requested);
         break;
      case RR_HAMLIB_OP_MODE_SET: {
         rmode_t mode = physical_mode(requested);
         if (mode == RIG_MODE_NONE) {
            return;
         }
         rc = rig_set_mode(rig, vfo, mode, RIG_PASSBAND_NORMAL);
         break;
      }
      case RR_HAMLIB_OP_WIDTH_SET: {
         rmode_t mode = RIG_MODE_NONE;
         pbwidth_t old_width = 0;
         if (!requested || rig_get_mode(rig, vfo, &mode, &old_width) != RIG_OK) {
            return;
         }
         rc = rig_set_mode(rig, vfo, mode, requested);
         break;
      }
      case RR_HAMLIB_OP_SWAP:
         rc = rig_vfo_op(rig, RIG_VFO_A, RIG_OP_XCHG);
         break;
      case RR_HAMLIB_OP_SPLIT_SET:
         if (requested > 1) {
            return;
         }
         rc = rig_set_split_vfo(rig, vfo, requested ? RIG_SPLIT_ON : RIG_SPLIT_OFF, index == 0 ? RIG_VFO_B : RIG_VFO_A);
         break;
      /* POWER_SET requires capability calibration and cannot safely use a
       * generic uncalibrated value. Refuse until that mapping is migrated. */
      default:
         return;
   }
   if (reply[0] == 3 && operation == RR_HAMLIB_OP_POLL)
      return; /* valid RX, explicitly unknown PTT */
   reply[0] = rc == RIG_OK ? 0 : 1;
}
/* CAT I/O runs separately from the IPC reader. Serial timeouts must never
 * prevent PONG/HEARTBEAT handling or cause spurious watchdog faults. Only one
 * CAT request is in flight; the independent lease watchdog remains active. */
typedef struct {
   pthread_mutex_t mutex;
   pthread_cond_t wake;
   pthread_t thread;
   RIG *rig;
   tx_watchdog_t *watch;
   uint8_t command[RR_HAMLIB_IPC_COMMAND_SIZE];
   uint8_t result[RR_HAMLIB_IPC_RESULT_SIZE];
   uint16_t type;
   uint32_t sequence, result_size;
   bool pending, busy, complete, stopping;
} cat_task_t;
static void *cat_task_main(void *user) {
   cat_task_t *task = user;
   for (;;) {
      pthread_mutex_lock(&task->mutex);
      while (!task->pending && !task->stopping) {
         pthread_cond_wait(&task->wake, &task->mutex);
      }
      if (task->stopping) {
         pthread_mutex_unlock(&task->mutex);
         break;
      }
      uint16_t type = task->type;
      uint8_t command[RR_HAMLIB_IPC_COMMAND_SIZE];
      memcpy(command, task->command, sizeof(command));
      task->pending = false;
      pthread_mutex_unlock(&task->mutex);

      uint8_t result[RR_HAMLIB_IPC_RESULT_SIZE] = {0};
      uint32_t size = type == RR_HAMLIB_IPC_REQUEST ? RR_HAMLIB_IPC_RESULT_SIZE : 1;
      int64_t started = monotonic_ms();
#if defined(RR_HAMLIB_TEST_SLOW_IO)
      /* Test-only slow CAT operation: prove PONG processing is independent
       * of the Hamlib thread. This branch is absent from packaged workers. */
      if (type == RR_HAMLIB_IPC_REQUEST && command[0] == RR_HAMLIB_OP_POLL) {
         struct timespec delay = {.tv_sec = 1, .tv_nsec = 350000000L};
         nanosleep(&delay, NULL);
      }
#endif
      if (type == RR_HAMLIB_IPC_REQUEST) {
         execute_command(task->rig, task->watch, command, result);
      } else {
         result[0] = ptt_release_verified(task->rig) ? 1 : 0;
         if (result[0]) {
            atomic_store(&task->watch->fault, true);
         }
      }
      int64_t elapsed = monotonic_ms() - started;
      if (elapsed > 1000) {
         fprintf(stderr, "rrhamlib: slow CAT %s operation=%u VFO=%c elapsed-ms=%lld status=%u\n", type == RR_HAMLIB_IPC_RELEASE ? "release" : "request",
                 (unsigned)command[0], command[1] == 0 ? 'A' : 'B', (long long)elapsed, (unsigned)result[0]);
      }
      pthread_mutex_lock(&task->mutex);
      memcpy(task->result, result, size);
      task->result_size = size;
      task->complete = true;
      pthread_mutex_unlock(&task->mutex);
   }
   return NULL;
}
static bool cat_task_submit(cat_task_t *task, uint16_t type, uint32_t seq, const uint8_t *payload) {
   pthread_mutex_lock(&task->mutex);
   bool free_slot = !task->busy && !task->stopping;
   if (free_slot) {
      task->type = type;
      task->sequence = seq;
      if (type == RR_HAMLIB_IPC_REQUEST) {
         memcpy(task->command, payload, sizeof(task->command));
      } else {
         memset(task->command, 0, sizeof(task->command));
         atomic_store(&task->watch->expires_ms, 0);
      }
      task->busy = true;
      task->pending = true;
      pthread_cond_signal(&task->wake);
   }
   pthread_mutex_unlock(&task->mutex);
   return free_slot;
}
static void cat_task_stop(cat_task_t *task) {
   pthread_mutex_lock(&task->mutex);
   task->stopping = true;
   pthread_cond_signal(&task->wake);
   pthread_mutex_unlock(&task->mutex);
   pthread_join(task->thread, NULL);
   pthread_cond_destroy(&task->wake);
   pthread_mutex_destroy(&task->mutex);
}
static int parse_int(const char *value, int low, int high, int *out) {
   if (!value || !*value) {
      return -1;
   }
   char *end = NULL;
   errno = 0;
   long number = strtol(value, &end, 10);
   if (errno || !end || *end || number < low || number > high) {
      return -1;
   }
   *out = (int)number;
   return 0;
}
static int run(int fd, pid_t parent, int model, const char *device, int baud, int timeout) {
   if (prctl(PR_SET_PDEATHSIG, SIGTERM) || getppid() != parent) {
      return 3;
   }
   struct sigaction sa = {.sa_handler = stop_signal};
   sigemptyset(&sa.sa_mask);
   if (sigaction(SIGTERM, &sa, NULL) || sigaction(SIGINT, &sa, NULL)) {
      return 3;
   }
   /* Refuse unrelated callers or wrong transport; no public socket listener. */
   int kind = 0;
   socklen_t length = sizeof(kind);
   if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &kind, &length) || length != sizeof(kind) || kind != SOCK_SEQPACKET) {
      return 3;
   }
#ifdef SO_PEERCRED
   struct ucred peer;
   length = sizeof(peer);
   if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) || length != sizeof(peer) || peer.pid != parent || peer.uid != getuid()) {
      return 3;
   }
#endif
   int flags = fcntl(fd, F_GETFL);
   if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK)) {
      return 3;
   }
   RIG *rig = rig_init(model);
   if (!rig) {
      fprintf(stderr, "rrhamlib: rig_init(model=%d) failed for hamlib.device=%s\n", model, device);
      return 4;
   }
   char speed[32], timeout_string[32];
   snprintf(speed, sizeof(speed), "%d", baud);
   snprintf(timeout_string, sizeof(timeout_string), "%d", timeout);
   int configured = rig_set_conf(rig, rig_token_lookup(rig, "rig_pathname"), device);
   if (configured != RIG_OK) {
      fprintf(stderr, "rrhamlib: cannot set rig_pathname=%s (model=%d): %s\n", device, model, rigerror(configured));
      rig_cleanup(rig);
      return 4;
   }
   rig_set_conf(rig, rig_token_lookup(rig, "serial_speed"), speed);
   rig_set_conf(rig, rig_token_lookup(rig, "timeout"), timeout_string);
   rig_set_conf(rig, rig_token_lookup(rig, "retry"), "0");
   int opened = rig_open(rig);
   if (opened != RIG_OK) {
      fprintf(stderr, "rrhamlib: rig_open failed for model=%d hamlib.device=%s: %s\n", model, device, rigerror(opened));
      rig_cleanup(rig);
      return 4;
   }

   /* The worker never assumes a transmitter is unkeyed after a failure.
    * Do not announce readiness without independent CAT confirmation.
    */
   if (ptt_release_verified(rig)) {
      fprintf(stderr, "rrhamlib: startup PTT OFF not confirmed; refusing service\n");
      rig_close(rig);
      rig_cleanup(rig);
      return 5;
   }
   tx_watchdog_t watch = {.rig = rig, .fd = fd};
   atomic_init(&watch.expires_ms, 0);
   atomic_init(&watch.last_pong_ms, 0);
   atomic_init(&watch.awaiting_ping, 0);
   atomic_init(&watch.control_active, false);
   atomic_init(&watch.fault, false);
   atomic_init(&watch.stopping, false);
   pthread_t watch_thread;
   if (pthread_create(&watch_thread, NULL, tx_watchdog_main, &watch)) {
      rig_close(rig);
      rig_cleanup(rig);
      return 5;
   }
   cat_task_t task = {.rig = rig, .watch = &watch};
   if (pthread_mutex_init(&task.mutex, NULL)) {
      atomic_store(&watch.stopping, true);
      pthread_join(watch_thread, NULL);
      rig_close(rig);
      rig_cleanup(rig);
      return 5;
   }
   if (pthread_cond_init(&task.wake, NULL)) {
      pthread_mutex_destroy(&task.mutex);
      atomic_store(&watch.stopping, true);
      pthread_join(watch_thread, NULL);
      rig_close(rig);
      rig_cleanup(rig);
      return 5;
   }
   if (pthread_create(&task.thread, NULL, cat_task_main, &task)) {
      pthread_cond_destroy(&task.wake);
      pthread_mutex_destroy(&task.mutex);
      atomic_store(&watch.stopping, true);
      pthread_join(watch_thread, NULL);
      rig_close(rig);
      rig_cleanup(rig);
      return 5;
   }
   uint8_t packet[MAX_PACKET];
   rr_hamlib_ipc_header_t h;
   /* Snapshot the connected rig's Hamlib state, including rigctld's
    * dump_state overrides. No CAT write/probe, and never TX authorization. */
   rr_hamlib_caps_snapshot_t caps={0};
   /* VFO inventory belongs to the live rig_state, not struct rig_caps. */
   caps.bits[0]=(uint64_t)(unsigned)rig->state.vfo_list;
   caps.bits[1]=(uint64_t)rig->state.mode_list;
   caps.bits[2]=(uint64_t)rig->state.has_get_func;
   caps.bits[3]=(uint64_t)rig->state.has_set_func;
   caps.bits[4]=(uint64_t)rig->state.has_get_level;
   caps.bits[5]=(uint64_t)rig->state.has_set_level;
   caps.bits[6]=(uint64_t)rig->state.has_get_parm;
   caps.bits[7]=(uint64_t)rig->state.has_set_parm;
   caps.bits[8]=(uint64_t)rig->state.vfo_ops;
   caps.bits[9]=(uint64_t)rig->state.scan_ops;
   caps.bits[10]=(uint64_t)(unsigned)rig->state.targetable_vfo;
   caps.model_id=(uint32_t)rig->state.rig_model;
   snprintf(caps.manufacturer,sizeof(caps.manufacturer),"%s",
            rig->state.mfg_name ? rig->state.mfg_name :
            rig->caps && rig->caps->mfg_name ? rig->caps->mfg_name : "");
   snprintf(caps.model,sizeof(caps.model),"%s",
            rig->state.model_name ? rig->state.model_name :
            rig->caps && rig->caps->model_name ? rig->caps->model_name : "");
   snprintf(caps.version,sizeof(caps.version),"%s",
            rig->state.version ? rig->state.version :
            rig->caps && rig->caps->version ? rig->caps->version : "");
   for (unsigned i=0;i<HAMLIB_FRQRANGESIZ;i++) {
      const freq_range_t *rx=&rig->state.rx_range_list[i];
      const freq_range_t *tx=&rig->state.tx_range_list[i];
      if (rx->startf>0 && rx->endf>=rx->startf) {
         uint64_t lo=(uint64_t)rx->startf,hi=(uint64_t)rx->endf;
         if (!caps.rx_min_hz || lo<caps.rx_min_hz) caps.rx_min_hz=lo;
         if (hi>caps.rx_max_hz) caps.rx_max_hz=hi;
      }
      if (tx->startf>0 && tx->endf>=tx->startf) {
         uint64_t lo=(uint64_t)tx->startf,hi=(uint64_t)tx->endf;
         if (!caps.tx_min_hz || lo<caps.tx_min_hz) caps.tx_min_hz=lo;
         if (hi>caps.tx_max_hz) caps.tx_max_hz=hi;
      }
   }
   const unsigned range_limit = (unsigned)HAMLIB_FRQRANGESIZ < RR_HAMLIB_CAPS_RANGES
                                   ? (unsigned)HAMLIB_FRQRANGESIZ : RR_HAMLIB_CAPS_RANGES;
   for (unsigned i=0;i<range_limit;i++) {
      const freq_range_t *rx=&rig->state.rx_range_list[i];
      const freq_range_t *tx=&rig->state.tx_range_list[i];
      if (rx->startf>0 && rx->endf>=rx->startf) {
         rr_hamlib_caps_range_t *r=&caps.rx[caps.rx_count++];
         r->start_hz=(uint64_t)rx->startf;
         r->end_hz=(uint64_t)rx->endf;
         r->modes=(uint64_t)rx->modes;
      }
      if (tx->startf>0 && tx->endf>=tx->startf) {
         rr_hamlib_caps_range_t *r=&caps.tx[caps.tx_count++];
         r->start_hz=(uint64_t)tx->startf;
         r->end_hz=(uint64_t)tx->endf;
         r->modes=(uint64_t)tx->modes;
      }
   }
   const unsigned filter_limit = (unsigned)HAMLIB_FLTLSTSIZ < RR_HAMLIB_CAPS_FILTERS
                                    ? (unsigned)HAMLIB_FLTLSTSIZ : RR_HAMLIB_CAPS_FILTERS;
   for (unsigned i=0;i<filter_limit;i++) {
      if (RIG_IS_FLT_END(rig->state.filters[i])) break;
      rr_hamlib_caps_item_t *item=&caps.filters[caps.filter_count++];
      item->modes=(uint64_t)rig->state.filters[i].modes;
      item->frequency_hz=(uint64_t)rig->state.filters[i].width;
   }
   const unsigned step_limit = (unsigned)HAMLIB_TSLSTSIZ < RR_HAMLIB_CAPS_STEPS
                                  ? (unsigned)HAMLIB_TSLSTSIZ : RR_HAMLIB_CAPS_STEPS;
   for (unsigned i=0;i<step_limit;i++) {
      if (RIG_IS_TS_END(rig->state.tuning_steps[i])) break;
      rr_hamlib_caps_item_t *item=&caps.steps[caps.step_count++];
      item->modes=(uint64_t)rig->state.tuning_steps[i].modes;
      item->frequency_hz=(uint64_t)rig->state.tuning_steps[i].ts;
   }
   uint8_t advertised[RR_HAMLIB_CAPS_SIZE];
   if (!rr_hamlib_caps_encode(advertised,sizeof(advertised),&caps)) goto disconnected;
   fprintf(stderr,"rrhamlib: capabilities model=%u %s %s VFOs=0x%llx modes=0x%llx RX=%llu..%llu Hz TX=%llu..%llu Hz (hints; live CAT validates)\n",
           caps.model_id,caps.manufacturer,caps.model,
           (unsigned long long)caps.bits[0],(unsigned long long)caps.bits[1],
           (unsigned long long)caps.rx_min_hz,(unsigned long long)caps.rx_max_hz,
           (unsigned long long)caps.tx_min_hz,(unsigned long long)caps.tx_max_hz);
   if (send_packet(fd, RR_HAMLIB_IPC_HELLO, 0, advertised, sizeof(advertised))) {
      goto disconnected;
   }
   bool accepted = false;
   int64_t last_heartbeat = monotonic_ms();
   int status = 0;
   while (!quitting && getppid() == parent) {
      /* Forward results once CAT finishes; keep reading IPC while it runs. */
      uint8_t reply[RR_HAMLIB_IPC_RESULT_SIZE] = {0};
      uint8_t op = 0, vfo_index = 0;
      uint16_t task_type = 0;
      uint32_t task_seq = 0, task_size = 0;
      pthread_mutex_lock(&task.mutex);
      if (task.complete) {
         task_type = task.type;
         task_seq = task.sequence;
         task_size = task.result_size;
         op = task.command[0];
         vfo_index = task.command[1];
         memcpy(reply, task.result, task_size);
         task.complete = false;
         task.busy = false;
      }
      pthread_mutex_unlock(&task.mutex);
      if (task_type) {
         uint16_t response = task_type == RR_HAMLIB_IPC_RELEASE ? RR_HAMLIB_IPC_RELEASE_RESULT : RR_HAMLIB_IPC_REPLY;
         if (send_packet(fd, response, task_seq, reply, task_size)) {
            status = 6;
            break;
         }
         /* A failed read is not an ordinary rejected tuning command:
          * the CAT link may be lost, so retire the child after replying. */
         if (task_type == RR_HAMLIB_IPC_REQUEST && op == RR_HAMLIB_OP_POLL && reply[0] != 0 && reply[0] != 2 && reply[0] != 3) {
            fprintf(stderr,
                    "rrhamlib: CAT observation failed on VFO %c; "
                    "retiring worker (PTT state UNKNOWN)\n",
                    vfo_index == 0 ? 'A' : 'B');
            status = 7;
            break;
         }
      }
      int64_t now = monotonic_ms();
      if (now < 0 || now - last_heartbeat > 3000) {
         status = 6;
         break;
      }
      struct pollfd p = {.fd = fd, .events = POLLIN};
      int ready = poll(&p, 1, 100);
      if (ready < 0 && errno == EINTR) {
         continue;
      }
      if (ready <= 0) {
         if (ready < 0) {
            status = 6;
            break;
         }
         continue;
      }
      if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
         status = 6;
         break;
      }
      if (!(p.revents & POLLIN) || receive_packet(fd, &h, packet, sizeof(packet))) {
         status = 6;
         break;
      }
      const uint8_t *payload = packet + RR_HAMLIB_IPC_HEADER_SIZE;
      if (!accepted) {
         if (h.type != RR_HAMLIB_IPC_HELLO_ACK || h.payload_size != 0) {
            status = 6;
            break;
         }
         accepted = true;
         last_heartbeat = now;
         atomic_store(&watch.last_pong_ms, now);
         atomic_store(&watch.control_active, true);
         continue;
      }
      if (h.type == RR_HAMLIB_IPC_PONG) {
         /* Stale or duplicate responses never refresh liveness. */
         if (h.payload_size || h.sequence == 0 || h.sequence != atomic_load(&watch.awaiting_ping)) {
            status = 6;
            break;
         }
         atomic_store(&watch.last_pong_ms, monotonic_ms());
         atomic_store(&watch.awaiting_ping, 0);
         continue;
      }
      if (h.type == RR_HAMLIB_IPC_HEARTBEAT && h.payload_size == 0) {
         last_heartbeat = now;
         continue;
      }
      /* An isolated CAT worker handles both normal commands and key-up.
       * The reader still processes PONG and HEARTBEAT during serial I/O. */
      if (h.type == RR_HAMLIB_IPC_REQUEST || h.type == RR_HAMLIB_IPC_RELEASE) {
         if ((h.type == RR_HAMLIB_IPC_REQUEST && h.payload_size != RR_HAMLIB_IPC_COMMAND_SIZE) || (h.type == RR_HAMLIB_IPC_RELEASE && h.payload_size != 0) ||
             !cat_task_submit(&task, h.type, h.sequence, payload)) {
            status = 6;
            break;
         }
         continue;
      }
      if (h.type == RR_HAMLIB_IPC_LEASE_RENEW) {
         /* No implicit renewals from heartbeat. Expired/faulted children
          * must be discarded and replaced before a new TX is possible.
          */
         uint8_t failure = 1;
         if (h.payload_size == 0 && !atomic_load(&watch.fault)) {
            int64_t deadline = atomic_load(&watch.expires_ms);
            if (deadline == 0 || deadline > monotonic_ms()) {
               atomic_store(&watch.expires_ms, monotonic_ms() + TX_LEASE_MS);
               failure = 0;
            } else {
               atomic_store(&watch.fault, true);
            }
         }
         if (send_packet(fd, RR_HAMLIB_IPC_REPLY, h.sequence, &failure, 1)) {
            status = 6;
            break;
         }
         continue;
      }
      (void)payload;
      status = 6;
      break;
   }
   /* Keep the lease watchdog active until the CAT job is reaped.
    * On a wedged driver the parent still terminates the child fail-closed. */
   cat_task_stop(&task);
   atomic_store(&watch.stopping, true);
   pthread_join(watch_thread, NULL);
   if (ptt_release_verified(rig)) {
      fprintf(stderr, "rrhamlib: shutdown PTT OFF not confirmed; radio state UNKNOWN\n");
      status = 7;
   }
   rig_close(rig);
   rig_cleanup(rig);
   return status;
disconnected:
   cat_task_stop(&task);
   atomic_store(&watch.stopping, true);
   pthread_join(watch_thread, NULL);
   int confirmed = ptt_release_verified(rig) == 0;
   if (!confirmed) {
      fprintf(stderr, "rrhamlib: disconnect PTT release unconfirmed; radio state UNKNOWN\n");
   }
   rig_close(rig);
   rig_cleanup(rig);
   return confirmed ? 6 : 7;
}
int main(int argc, char **argv) {
   int model = 0, baud = 38400, timeout = 250, parent = 0;
   const char *device = NULL;
   /* Private command line. Parent supplies socketpair on fd 3. */
   if (argc != 11 || strcmp(argv[1], "--parent") || parse_int(argv[2], 1, INT_MAX, &parent) || strcmp(argv[3], "--model") ||
       parse_int(argv[4], 1, INT_MAX, &model) || strcmp(argv[5], "--device") || !(device = argv[6]) || !*device || strcmp(argv[7], "--baud") ||
       parse_int(argv[8], 1, 4000000, &baud) || strcmp(argv[9], "--timeout-ms") || parse_int(argv[10], 1, 5000, &timeout)) {
      fprintf(stderr, "usage: rrhamlib --parent PID --model ID --device PATH --baud RATE --timeout-ms MS\n");
      return 2;
   }
   return run(WORKER_FD, (pid_t)parent, model, device, baud, timeout);
}
