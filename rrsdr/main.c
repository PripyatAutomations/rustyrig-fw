// SPDX-License-Identifier: GPL-2.0-only
/* One local worker owns one RTL-SDR. Unix seqpacket clients own one slice
 * each. No network listener, no hardware retuning by slice clients. */
#include "owner.h"
#include "rtl.h"
#include "slice.h"
#include "waterfall.h"
#include <rrbridge/spectrum.row.h>
#include <rtl-sdr.h>
#include <errno.h>
#include <stddef.h>
#include <time.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

/* Linux abstract Unix sockets are kernel-released on process exit and
 * independent of the service/user UID, umask, and writable lock directories.
 * This enforces one USB owner per dongle across rrclient and rrserver. */
static uint64_t serial_hash(const char *serial) {
   uint64_t h = UINT64_C(14695981039346656037);
   for (const unsigned char *p = (const unsigned char *)serial; *p; p++) {
      h ^= *p;
      h *= UINT64_C(1099511628211);
   }
   return h;
}
static socklen_t lock_address(struct sockaddr_un *addr, const char *serial, const char *type) {
   memset(addr, 0, sizeof(*addr));
   addr->sun_family = AF_UNIX;
   int n = snprintf(addr->sun_path + 1, sizeof(addr->sun_path) - 1, "rustyrig-rtlsdr-%016llx-%s", (unsigned long long)serial_hash(serial), type);
   if (n < 0 || (size_t)n >= sizeof(addr->sun_path) - 1) {
      return 0;
   }
   return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + (size_t)n);
}
static int ownership_bind(const char *serial, const char *type) {
   struct sockaddr_un addr;
   socklen_t size = lock_address(&addr, serial, type);
   if (!size) {
      return -1;
   }
   int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
   if (fd < 0) {
      return -1;
   }
   if (bind(fd, (struct sockaddr *)&addr, size) < 0) {
      close(fd);
      return -1;
   }
   return fd;
}
/* connect() succeeds only while a server has an active priority socket. */
static bool server_claiming(const char *serial) {
   struct sockaddr_un addr;
   socklen_t size = lock_address(&addr, serial, "server");
   if (!size) {
      return false;
   }
   int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
   if (fd < 0) {
      return false;
   }
   bool present = connect(fd, (struct sockaddr *)&addr, size) == 0;
   close(fd);
   return present;
}
static void delay_ms(long milliseconds) {
   struct timespec pause = {.tv_sec = milliseconds / 1000, .tv_nsec = (milliseconds % 1000) * 1000000};
   while (nanosleep(&pause, &pause) < 0 && errno == EINTR) {
   }
}
#define IQ_BYTES 16384u
#define IQ_DEPTH 16u
struct worker {
   rrsdr_owner *owner;
   rrsdr_waterfall *waterfall;
   int waterfall_slot;
   uint32_t waterfall_sequence;
   pthread_mutex_t lock;
   int fd[RRSDR_MAX_SLICES];
   bool active[RRSDR_MAX_SLICES];
   uint64_t drops[RRSDR_MAX_SLICES];
   pthread_mutex_t iq_lock;
   unsigned head, count;
   size_t lengths[IQ_DEPTH];
   uint8_t iq[IQ_DEPTH][IQ_BYTES];
   atomic_uint_fast64_t iq_drops;
};
static volatile sig_atomic_t stopping;
static void stop(int sig) {
   (void)sig;
   stopping = 1;
}
static void capture(void *user, const uint8_t *iq, size_t n) {
   struct worker *w = user;
   while (n) {
      size_t take = n > IQ_BYTES / 2 ? IQ_BYTES / 2 : n;
      pthread_mutex_lock(&w->iq_lock);
      if (w->count == IQ_DEPTH) {
         w->head = (w->head + 1) % IQ_DEPTH;
         w->count--;
         atomic_fetch_add(&w->iq_drops, 1);
      }
      unsigned i = (w->head + w->count) % IQ_DEPTH;
      memcpy(w->iq[i], iq, take * 2);
      w->lengths[i] = take;
      w->count++;
      pthread_mutex_unlock(&w->iq_lock);
      iq += take * 2;
      n -= take;
   }
}
/* Local protocol: P followed by little-endian PCM, W followed by\n * hardware-center/rate/bins and FFT magnitudes; R followed by text.
 * Send is bounded; slow clients lose whole records, never block capture. */
static void output(void *user, unsigned slot, const int16_t *pcm, size_t n) {
   struct worker *w = user;
   uint8_t packet[1 + 112];
   if (n > 56) {
      return;
   }
   packet[0] = 'P';
   for (size_t i = 0; i < n; i++) {
      uint16_t v = (uint16_t)pcm[i];
      packet[1 + 2 * i] = (uint8_t)v;
      packet[2 + 2 * i] = (uint8_t)(v >> 8);
   }
   pthread_mutex_lock(&w->lock);
   if (w->active[slot] && send(w->fd[slot], packet, 1 + 2 * n, MSG_DONTWAIT | MSG_NOSIGNAL) < 0) {
      w->drops[slot]++;
   }
   pthread_mutex_unlock(&w->lock);
}
/* Dedicated hardware spectrum resource, not a waterfall for each slice.
 * Normalize into the existing rrbridge spectrum-row IPC contract. */
static void waterfall_output(struct worker *w, const uint8_t *iq, size_t n) {
   uint8_t bins[RRSDR_WF_RECORD_SIZE];
   if (!w->waterfall || w->waterfall_slot < 0 || !rrsdr_waterfall_feed(w->waterfall, iq, n, bins, sizeof(bins))) {
      return;
   }
   rr_bridge_spectrum_row row = {0};
   uint32_t center = (uint32_t)bins[1] | (uint32_t)bins[2] << 8 | (uint32_t)bins[3] << 16 | (uint32_t)bins[4] << 24;
   uint32_t rate = (uint32_t)bins[5] | (uint32_t)bins[6] << 8 | (uint32_t)bins[7] << 16 | (uint32_t)bins[8] << 24;
   row.magic = RR_BRIDGE_SPECTRUM_MAGIC;
   row.version = 1;
   row.bins = RR_BRIDGE_SPECTRUM_BINS;
   row.low_hz = center > rate / 2 ? (uint64_t)center - rate / 2 : 1;
   row.high_hz = (uint64_t)center + rate / 2;
   row.sequence = ++w->waterfall_sequence;
   memcpy(row.power, bins + 11, RR_BRIDGE_SPECTRUM_BINS);
   uint8_t record[1 + sizeof(row)];
   record[0] = 'W';
   memcpy(record + 1, &row, sizeof(row));
   pthread_mutex_lock(&w->lock);
   int slot = w->waterfall_slot;
   if (slot >= 0 && w->fd[slot] >= 0 && send(w->fd[slot], record, sizeof(record), MSG_DONTWAIT | MSG_NOSIGNAL) < 0) {
      w->drops[slot]++;
   }
   pthread_mutex_unlock(&w->lock);
}
static void reply(int fd, const char *s) {
   (void)send(fd, s, strlen(s), MSG_DONTWAIT | MSG_NOSIGNAL);
}
static void disconnect(struct worker *w, unsigned slot) {
   rrsdr_owner_remove(w->owner, slot);
   pthread_mutex_lock(&w->lock);
   if (w->fd[slot] >= 0) {
      close(w->fd[slot]);
   }
   w->fd[slot] = -1;
   w->active[slot] = false;
   if (w->waterfall_slot == (int)slot) {
      w->waterfall_slot = -1;
   }
   w->drops[slot] = 0;
   pthread_mutex_unlock(&w->lock);
}
static void command(struct worker *w, unsigned slot) {
   char buf[128], mode[16], tail;
   ssize_t n = recv(w->fd[slot], buf, sizeof(buf) - 1, MSG_TRUNC);
   if (n <= 0 || (size_t)n >= sizeof(buf)) {
      disconnect(w, slot);
      return;
   }
   buf[n] = 0;
   unsigned hz;
   if (sscanf(buf, "TUNE %u %15s %c", &hz, mode, &tail) == 2) {
      bool ok = w->active[slot] ? rrsdr_owner_tune(w->owner, slot, hz, mode) : rrsdr_owner_add(w->owner, slot, hz, mode);
      pthread_mutex_lock(&w->lock);
      if (ok) {
         w->active[slot] = true;
      }
      reply(w->fd[slot], ok ? "R OK" : "R INVALID");
      pthread_mutex_unlock(&w->lock);
   } else if (!strcmp(buf, "WATERFALL ON") || !strcmp(buf, "WATERFALL OFF")) {
      pthread_mutex_lock(&w->lock);
      bool on = !strcmp(buf, "WATERFALL ON");
      bool allowed = !on || w->waterfall_slot < 0 || w->waterfall_slot == (int)slot;
      if (allowed) {
         if (on) {
            w->waterfall_slot = (int)slot;
         } else if (w->waterfall_slot == (int)slot) {
            w->waterfall_slot = -1;
         }
      }
      reply(w->fd[slot], allowed ? "R OK" : "R BUSY");
      pthread_mutex_unlock(&w->lock);
   } else if (!strcmp(buf, "STATS")) {
      char response[128];
      pthread_mutex_lock(&w->lock);
      snprintf(response, sizeof(response), "R drops=%llu iq-drops=%llu", (unsigned long long)w->drops[slot], (unsigned long long)atomic_load(&w->iq_drops));
      reply(w->fd[slot], response);
      pthread_mutex_unlock(&w->lock);
   } else {
      reply(w->fd[slot], "R INVALID");
   }
}
static bool parse(const char *s, long long low, long long high, long long *out) {
   char *end = NULL;
   errno = 0;
   long long v = strtoll(s, &end, 10);
   if (errno || end == s || *end || v < low || v > high) {
      return false;
   }
   *out = v;
   return true;
}
/* Discovery never opens a radio, changes center frequency or starts
 * capture. The machine-readable serial column is the same identifier used
 * by rrsdr_rtl_open(), so devices need no guessed /dev/bus/usb path. */
static int list_devices(void) {
   uint32_t count = rtlsdr_get_device_count();
   if (!count) {
      fprintf(stderr, "rrsdr: librtlsdr found no supported USB receivers. "
                      "Check rtl_test -t, USB access and driver support; "
                      "lsusb alone does not establish librtlsdr visibility.\n");
   }
   unsigned listed = 0;
   for (uint32_t i = 0; i < count; i++) {
      char manufacturer[256] = {0}, product[256] = {0}, serial[256] = {0};
      int rc = rtlsdr_get_device_usb_strings(i, manufacturer, product, serial);
      if (rc < 0 || !serial[0]) {
         fprintf(stderr,
                 "rrsdr: device %u (%s) detected, but reading its USB serial "
                 "failed (code %d). Check USB permissions, reconnect the "
                 "dongle, and try rtl_test -t.\n",
                 i, rtlsdr_get_device_name(i), rc);
         continue;
      }
      /* Fixed tab-separated columns; strip embedded controls so USB
       * string descriptors cannot manufacture extra inventory records. */
      char *columns[] = {manufacturer, product, serial};
      for (unsigned c = 0; c < 3; c++) {
         for (char *p = columns[c]; *p; p++) {
            if ((unsigned char)*p < 32 || (unsigned char)*p >= 127) {
               *p = ' ';
            }
         }
      }
      printf("%u\t%s\t%s\t%s\n", i, serial, manufacturer, product);
      listed++;
   }
   /* A nonzero status prevents the admin UI from mistaking an unreadable
    * USB descriptor for an empty, successfully completed inventory. */
   return count && !listed ? 1 : 0;
}
int main(int argc, char **argv) {
   if (argc == 2 && !strcmp(argv[1], "--list")) {
      return list_devices();
   }
   long long center, ppm = 0, gain = -1;
   if (argc < 4 || argc > 6 || !parse(argv[3], 1000000, UINT32_MAX - 1000000u, &center) || (argc > 4 && !parse(argv[4], -1000, 1000, &ppm)) ||
       (argc > 5 && !parse(argv[5], -1, 1000, &gain))) {
      fprintf(stderr, "Usage: rrsdr SOCKET RTL_SERIAL CENTER_HZ [PPM [GAIN_TENTHS]]\n");
      return 2;
   }
   struct sockaddr_un addr = {.sun_family = AF_UNIX};
   if (argv[1][0] != '/' || strlen(argv[1]) >= sizeof(addr.sun_path)) {
      return 2;
   }
   strcpy(addr.sun_path, argv[1]);
   const bool server_role = getenv("RRSDR_OWNER_ROLE") && !strcmp(getenv("RRSDR_OWNER_ROLE"), "server");
   int priority_fd = -1;
   if (server_role) {
      priority_fd = ownership_bind(argv[2], "server");
      if (priority_fd < 0) {
         fprintf(stderr, "rrsdr: server priority lease already held for %s\n", argv[2]);
         return 1;
      }
   } else if (server_claiming(argv[2])) {
      fprintf(stderr, "rrsdr: server owns or requests %s; use a cluster slice\\n", argv[2]);
      return 1;
   }
   int usb_lock = -1;
   /* The server announces intent before waiting so a client worker yields.
    * The client never waits: owner contention fails closed. */
   for (unsigned attempts = 0; attempts < (server_role ? 100u : 1u); attempts++) {
      usb_lock = ownership_bind(argv[2], "usb");
      if (usb_lock >= 0) {
         break;
      }
      if (!server_role) {
         break;
      }
      delay_ms(50);
   }
   if (usb_lock < 0 || (!server_role && server_claiming(argv[2]))) {
      fprintf(stderr, "rrsdr: RTL-SDR %s is reserved by another owner\\n", argv[2]);
      if (usb_lock >= 0) {
         close(usb_lock);
      }
      if (priority_fd >= 0) {
         close(priority_fd);
      }
      return 1;
   }
   struct worker w = {0};
   w.waterfall_slot = -1;
   for (unsigned i = 0; i < RRSDR_MAX_SLICES; i++) {
      w.fd[i] = -1;
   }
   pthread_mutex_init(&w.lock, NULL);
   pthread_mutex_init(&w.iq_lock, NULL);
   atomic_init(&w.iq_drops, 0);
   w.owner = rrsdr_owner_create((uint32_t)center, output, &w);
   if (!w.owner) {
      close(usb_lock);
      if (priority_fd >= 0) {
         close(priority_fd);
      }
      return 1;
   }
   w.waterfall = rrsdr_waterfall_new((uint32_t)center, RRSDR_INPUT_RATE);
   if (!w.waterfall) {
      rrsdr_waterfall_free(w.waterfall);
      rrsdr_owner_destroy(w.owner);
      close(usb_lock);
      if (priority_fd >= 0) {
         close(priority_fd);
      }
      return 1;
   }
   int listener = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
   umask(0077);
   if (listener < 0 || bind(listener, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
      perror("rrsdr bind");
      if (listener >= 0) {
         close(listener);
      }
      rrsdr_waterfall_free(w.waterfall);
      rrsdr_owner_destroy(w.owner);
      close(usb_lock);
      if (priority_fd >= 0) {
         close(priority_fd);
      }
      return 1;
   }
   if (listen(listener, RRSDR_MAX_SLICES) < 0) {
      perror("rrsdr listen");
      close(listener);
      unlink(addr.sun_path);
      rrsdr_waterfall_free(w.waterfall);
      rrsdr_owner_destroy(w.owner);
      close(usb_lock);
      if (priority_fd >= 0) {
         close(priority_fd);
      }
      return 1;
   }
   struct sigaction sa = {.sa_handler = stop};
   sigemptyset(&sa.sa_mask);
   sigaction(SIGTERM, &sa, NULL);
   sigaction(SIGINT, &sa, NULL);
   rrsdr_rtl *rtl = rrsdr_rtl_open(argv[2], (uint32_t)center, (int)ppm, (int)gain, capture, &w);
   if (!rtl) {
      fprintf(stderr, "rrsdr: cannot open RTL-SDR %s\n", argv[2]);
   }
   while (!stopping && rrsdr_rtl_running(rtl)) {
      /* Give the server priority without ever transferring USB ownership
       * while the client is still reading samples. */
      if (!server_role && server_claiming(argv[2])) {
         fprintf(stderr, "rrsdr: yielding RTL-SDR %s to rrserver\\n", argv[2]);
         stopping = 1;
         break;
      }
      struct pollfd p[1 + RRSDR_MAX_SLICES] = {{.fd = listener, .events = POLLIN}};
      for (unsigned i = 0; i < RRSDR_MAX_SLICES; i++) {
         p[i + 1] = (struct pollfd){.fd = w.fd[i], .events = POLLIN};
      }
      int rc = poll(p, 1 + RRSDR_MAX_SLICES, 2);
      if (rc < 0 && errno != EINTR) {
         break;
      }
      for (unsigned i = 0; i < RRSDR_MAX_SLICES; i++) {
         if (p[i + 1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            disconnect(&w, i);
         } else if (p[i + 1].revents & POLLIN) {
            command(&w, i);
         }
      }
      if (p[0].revents & POLLIN) {
         int fd = accept(listener, NULL, NULL);
         if (fd >= 0) {
            fcntl(fd, F_SETFD, FD_CLOEXEC);
            fcntl(fd, F_SETFL, O_NONBLOCK);
            unsigned i = 0;
            while (i < RRSDR_MAX_SLICES && w.fd[i] >= 0) {
               i++;
            }
            if (i == RRSDR_MAX_SLICES) {
               reply(fd, "R BUSY");
               close(fd);
            } else {
               w.fd[i] = fd;
               reply(fd, "R READY");
            }
         }
      }
      for (unsigned b = 0; b < 4; b++) {
         uint8_t iq[IQ_BYTES];
         pthread_mutex_lock(&w.iq_lock);
         if (!w.count) {
            pthread_mutex_unlock(&w.iq_lock);
            break;
         }
         size_t n = w.lengths[w.head];
         memcpy(iq, w.iq[w.head], 2 * n);
         w.head = (w.head + 1) % IQ_DEPTH;
         w.count--;
         pthread_mutex_unlock(&w.iq_lock);
         rrsdr_owner_feed(w.owner, iq, n);
         waterfall_output(&w, iq, n);
      }
   }
   bool opened = rtl != NULL;
   rrsdr_rtl_close(rtl);
   for (unsigned i = 0; i < RRSDR_MAX_SLICES; i++) {
      disconnect(&w, i);
   }
   close(listener);
   unlink(addr.sun_path);
   rrsdr_owner_destroy(w.owner);
   rrsdr_waterfall_free(w.waterfall);
   pthread_mutex_destroy(&w.lock);
   pthread_mutex_destroy(&w.iq_lock);
   close(usb_lock);
   if (priority_fd >= 0) {
      close(priority_fd);
   }
   return opened && stopping ? 0 : 1;
}
