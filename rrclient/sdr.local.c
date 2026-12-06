// SPDX-License-Identifier: GPL-2.0-only
/* Client-local USB SDR. rrsdr is the sole hardware owner, exactly as on
 * rrserver. Multiple independent Unix SEQPACKET consumers are DDC slicers;
 * each produces a named 16k PCM source in the existing client patchbay.
 * rrbridge is intentionally never involved.
 */
#include <rrclient/sdr.local.h>
#include <rrclient/connman.h>
#include <librustyaxe/transport.h>
#include <rrclient/audio.h>
#include <rrclient/ui.h>
#include <rrclient/audio.engine.h>
#include <rrbridge/spectrum.row.h>
#include <librustyaxe/event-bus.h>
#include <librustyaxe/core.h>
#include <glib.h>
#include <errno.h>
#include <dirent.h>
#include <ctype.h>
#include <ifaddrs.h>
#include <arpa/inet.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define LOCAL_MAX_SLICES 8u
typedef struct {
   int fd;
   gint64 retry_at_us;
   gboolean in_use, ready, tuned;
   uint32_t frequency;
   char name[32], mode[8], source[64];
} client_slice_t;
typedef struct {
   GPid pid;
   guint timer;
   int waterfall_fd;
   gint64 waterfall_retry_at_us, server_check_at_us;
   gboolean waterfall_ready, waterfall_enabled, waterfall_wanted;
   gchar *directory, *path;
   char serial[128];
   uint32_t center;
   client_slice_t slices[LOCAL_MAX_SLICES];
} client_sdr_t;
static client_sdr_t local = {.waterfall_fd = -1};
const char *rrclient_sdr_local_server_profile(void);
static gboolean local_poll_dispatch(gpointer unused);
static void local_poll_wake_fast(void) {
   if (local.pid <= 0) {
      return;
   }
   if (local.timer) {
      g_source_remove(local.timer);
   }
   local.timer = g_timeout_add(10, local_poll_dispatch, NULL);
}

static bool valid_name(const char *name, size_t max) {
   return name && *name && strlen(name) < max && strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == strlen(name);
}
static bool valid_frequency(uint32_t center, uint32_t frequency) {
   return center >= 1000000u && center <= UINT32_MAX - 1000000u && frequency >= 1000000u && (int64_t)frequency - (int64_t)center >= -1000000 &&
          (int64_t)frequency - (int64_t)center <= 1000000;
}
static bool valid_mode(const char *mode) {
   return mode && (!strcmp(mode, "AM") || !strcmp(mode, "NFM"));
}
static void slice_disconnect(client_slice_t *slice) {
   if (slice->fd >= 0) {
      close(slice->fd);
      slice->fd = -1;
   }
   slice->ready = slice->tuned = FALSE;
}
bool rrclient_sdr_local_slice_remove(const char *name) {
   if (!valid_name(name, 32)) {
      return false;
   }
   for (unsigned i = 0; i < LOCAL_MAX_SLICES; i++) {
      client_slice_t *slice = &local.slices[i];
      if (!slice->in_use || strcmp(slice->name, name)) {
         continue;
      }
      slice_disconnect(slice);
      audio_local_rx_stop(slice->source);
      memset(slice, 0, sizeof(*slice));
      slice->fd = -1;
      event_emit("client.audio.route.changed", NULL, NULL);
      return true;
   }
   return false;
}
static void stop_worker(void) {
   if (local.pid <= 0) {
      return;
   }
   int status = 0;
   kill(local.pid, SIGTERM);
   bool reaped = false;
   for (unsigned i = 0; i < 40; i++) {
      pid_t rc = waitpid(local.pid, &status, WNOHANG);
      if (rc == local.pid || (rc < 0 && errno == ECHILD)) {
         reaped = true;
         break;
      }
      g_usleep(25000);
   }
   if (!reaped) {
      kill(local.pid, SIGKILL);
      (void)waitpid(local.pid, &status, 0);
   }
   g_spawn_close_pid(local.pid);
   local.pid = 0;
}
static void local_waterfall_disconnect(void) {
   if (local.waterfall_fd >= 0) {
      close(local.waterfall_fd);
   }
   local.waterfall_fd = -1;
   local.waterfall_ready = local.waterfall_enabled = FALSE;
}
void rrclient_sdr_local_waterfall_enable(bool enable) {
   if (local.waterfall_wanted == enable) {
      return;
   }
   local.waterfall_wanted = enable;
   if (!enable) {
      local_waterfall_disconnect();
   } else {
      local_poll_wake_fast();
   }
}
void rrclient_sdr_local_stop(void) {
   local_waterfall_disconnect();
   if (local.timer) {
      g_source_remove(local.timer);
      local.timer = 0;
   }
   /* Detach every PCM producer before closing the source process. */
   for (unsigned i = 0; i < LOCAL_MAX_SLICES; i++) {
      client_slice_t *slice = &local.slices[i];
      if (slice->fd >= 0) {
         close(slice->fd);
      }
      if (slice->in_use) {
         audio_local_rx_stop(slice->source);
      }
      memset(slice, 0, sizeof(*slice));
      slice->fd = -1;
   }
   stop_worker();
   if (local.path) {
      unlink(local.path);
      g_clear_pointer(&local.path, g_free);
   }
   if (local.directory) {
      rmdir(local.directory);
      g_clear_pointer(&local.directory, g_free);
   }
   local.serial[0] = 0;
   local.center = 0;
   event_emit("client.audio.route.changed", NULL, NULL);
   event_emit(RRCLIENT_LOCAL_SDR_RF_CHANGED, NULL, NULL);
}
bool rrclient_sdr_local_running(void) {
   return local.pid > 0;
}
const char *rrclient_sdr_local_serial(void) {
   return local.serial;
}
const char *rrclient_sdr_local_source(void) {
   return "local.sdr.0";
}
size_t rrclient_sdr_local_slices(char (*sources)[64], size_t capacity) {
   size_t count = 0;
   for (unsigned i = 0; i < LOCAL_MAX_SLICES; i++) {
      const client_slice_t *slice = &local.slices[i];
      if (!slice->in_use) {
         continue;
      }
      if (sources && count < capacity) {
         g_strlcpy(sources[count], slice->source, sizeof(sources[count]));
      }
      count++;
   }
   return count;
}

static void slice_connect(client_slice_t *slice) {
   if (!local.path || slice->fd >= 0 || !slice->in_use) {
      return;
   }
   struct sockaddr_un address = {.sun_family = AF_UNIX};
   if (strlen(local.path) >= sizeof(address.sun_path)) {
      return;
   }
   g_strlcpy(address.sun_path, local.path, sizeof(address.sun_path));
   int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
   if (fd < 0) {
      return;
   }
   if (connect(fd, (struct sockaddr *)&address, sizeof(address)) < 0) {
      close(fd);
      return;
   }
   slice->fd = fd;
}
static void slice_poll(client_slice_t *slice) {
   if (slice->fd < 0) {
      return;
   }
   for (unsigned i = 0; i < 64; i++) {
      unsigned char record[2048];
      ssize_t n = recv(slice->fd, record, sizeof(record), MSG_DONTWAIT);
      if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
         break;
      }
      if (n <= 0) {
         slice_disconnect(slice);
         break;
      }
      if (record[0] == 'R') {
         if (n >= 7 && !memcmp(record, "R READY", 7)) {
            slice->ready = TRUE;
            char cmd[64];
            int length = g_snprintf(cmd, sizeof(cmd), "TUNE %u %s", slice->frequency, slice->mode);
            if (length > 0 && (size_t)length < sizeof(cmd)) {
               (void)send(slice->fd, cmd, (size_t)length, MSG_DONTWAIT | MSG_NOSIGNAL);
            }
         } else if (n >= 4 && !memcmp(record, "R OK", 4)) {
            slice->tuned = TRUE;
            Log(LOG_INFO, "sdr.local", "Local slice %s: %u Hz %s -> %s", slice->name, slice->frequency, slice->mode, slice->source);
         } else if (n >= 9 && !memcmp(record, "R INVALID", 9)) {
            Log(LOG_WARN, "sdr.local", "Local slice %s rejected frequency/mode", slice->name);
            slice->tuned = FALSE;
         }
      } else if (record[0] == 'P' && slice->tuned && n > 1 && ((n - 1) & 1) == 0) {
         int16_t pcm[1024];
         size_t frames = ((size_t)n - 1) / 2;
         if (frames > G_N_ELEMENTS(pcm)) {
            continue;
         }
         for (size_t j = 0; j < frames; j++) {
            pcm[j] = (int16_t)((uint16_t)record[1 + 2 * j] | ((uint16_t)record[2 + 2 * j] << 8));
         }
         audio_local_rx_push_pcm(slice->source, pcm, frames);
      }
   }
}
/* Shared hardware-wide waterfall, one extra seqpacket socket per
 * physical USB owner, never one FFT/socket per independent demodulator. */
static void local_waterfall_poll(void) {
   if (local.pid <= 0 || !local.waterfall_wanted || !local.path) {
      local_waterfall_disconnect();
      return;
   }
   if (local.waterfall_fd < 0) {
      gint64 now = g_get_monotonic_time();
      if (now < local.waterfall_retry_at_us) {
         return;
      }
      local.waterfall_retry_at_us = now + 500000;
      struct sockaddr_un addr = {.sun_family = AF_UNIX};
      if (strlen(local.path) >= sizeof(addr.sun_path)) {
         return;
      }
      g_strlcpy(addr.sun_path, local.path, sizeof(addr.sun_path));
      int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
      if (fd < 0) {
         return;
      }
      if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
         close(fd);
         return;
      }
      local.waterfall_fd = fd;
   }
   for (unsigned i = 0; i < 16; i++) {
      uint8_t record[1 + sizeof(rr_bridge_spectrum_row)];
      ssize_t n = recv(local.waterfall_fd, record, sizeof(record), MSG_DONTWAIT | MSG_TRUNC);
      if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
         break;
      }
      if (n <= 0 || (size_t)n > sizeof(record)) {
         local_waterfall_disconnect();
         break;
      }
      if (record[0] == 'R') {
         if (n >= 7 && !memcmp(record, "R READY", 7)) {
            local.waterfall_ready = TRUE;
            const char *cmd = "WATERFALL ON";
            if (send(local.waterfall_fd, cmd, strlen(cmd), MSG_DONTWAIT | MSG_NOSIGNAL) != (ssize_t)strlen(cmd)) {
               local_waterfall_disconnect();
               break;
            }
         } else if (n >= 4 && !memcmp(record, "R OK", 4)) {
            local.waterfall_enabled = TRUE;
         } else {
            local_waterfall_disconnect();
            break;
         }
      } else if (record[0] == 'W' && local.waterfall_enabled && n == (ssize_t)sizeof(record)) {
         rr_bridge_spectrum_row row;
         memcpy(&row, record + 1, sizeof(row));
         if (rr_bridge_spectrum_valid(&row)) {
            rr_event_message_t event = {.name = RRCLIENT_LOCAL_SDR_RF_ROW, .payload = &row, .length = sizeof(row)};
            event_emit_message(&event);
         }
      } else {
         local_waterfall_disconnect();
         break;
      }
   }
}
static gboolean local_poll(gpointer unused) {
   (void)unused;
   if (local.pid <= 0) {
      local.timer = 0;
      return G_SOURCE_REMOVE;
   }
   /* The server can connect after a standalone client has already started
    * USB capture. Release it before the server allocates its first slice. */
   gint64 now = g_get_monotonic_time();
   if (now >= local.server_check_at_us) {
      /* Process inventory is a fallback safety check, not a realtime poll. */
      local.server_check_at_us = now + 15000000;
      if (rrclient_sdr_local_server_running()) {
         Log(LOG_INFO, "sdr.local", "Local rrserver process detected: releasing client USB ownership; request a Cluster SDR slice");
         local.timer = 0;
         rrclient_sdr_local_stop();
         return G_SOURCE_REMOVE;
      }
   }
   int status = 0;
   pid_t rc = waitpid(local.pid, &status, WNOHANG);
   if (rc == local.pid || (rc < 0 && errno == ECHILD)) {
      Log(LOG_WARN, "sdr.local", "rrsdr USB owner exited; stopping slices");
      local.timer = 0;
      rrclient_sdr_local_stop();
      return G_SOURCE_REMOVE;
   }
   for (unsigned i = 0; i < LOCAL_MAX_SLICES; i++) {
      client_slice_t *slice = &local.slices[i];
      if (!slice->in_use) {
         continue;
      }
      if (slice->fd < 0 && now >= slice->retry_at_us) {
         slice->retry_at_us = now + 500000;
         slice_connect(slice);
      }
      slice_poll(slice);
   }
   local_waterfall_poll();
   return G_SOURCE_CONTINUE;
}
static gboolean local_poll_dispatch(gpointer unused) {
   local.timer = 0; /* One-shot timer: adapt the next interval to demand. */
   gboolean result = local_poll(unused);
   if (result == G_SOURCE_CONTINUE && local.pid > 0 && !local.timer) {
      bool has_consumers = local.waterfall_wanted;
      for (unsigned i = 0; i < LOCAL_MAX_SLICES && !has_consumers; i++) {
         has_consumers = local.slices[i].in_use;
      }
      /* An idle USB owner needs only a periodic health/ownership check.
       * Live 16k PCM remains on the original 10ms poll cadence. */
      local.timer = g_timeout_add(has_consumers ? 10 : 250, local_poll_dispatch, NULL);
   }
   return G_SOURCE_REMOVE;
}
/* Compare an endpoint against this host without DNS/network operations:
 * loopback, machine hostname (possibly FQDN), or a bound interface IP. */
static bool local_server_host(const char *host) {
   if (!host || !*host) {
      return false;
   }
   if (!g_ascii_strcasecmp(host, "localhost") || !strcmp(host, "127.0.0.1") || !strcmp(host, "::1")) {
      return true;
   }
   char hostname[256] = {0};
   if (gethostname(hostname, sizeof(hostname) - 1) == 0 && *hostname) {
      if (!g_ascii_strcasecmp(host, hostname)) {
         return true;
      }
      size_t len = strlen(hostname);
      if (!g_ascii_strncasecmp(host, hostname, len) && host[len] == '.') {
         return true;
      }
   }
   struct in_addr a4;
   struct in6_addr a6;
   int family = inet_pton(AF_INET, host, &a4) == 1 ? AF_INET : inet_pton(AF_INET6, host, &a6) == 1 ? AF_INET6 : 0;
   if (!family) {
      return false;
   }
   struct ifaddrs *interfaces = NULL;
   if (getifaddrs(&interfaces) != 0) {
      return false;
   }
   bool found = false;
   for (struct ifaddrs *it = interfaces; it; it = it->ifa_next) {
      if (!it->ifa_addr || it->ifa_addr->sa_family != family) {
         continue;
      }
      if (family == AF_INET) {
         const struct sockaddr_in *addr = (const struct sockaddr_in *)it->ifa_addr;
         found = memcmp(&addr->sin_addr, &a4, sizeof(a4)) == 0;
      } else {
         const struct sockaddr_in6 *addr = (const struct sockaddr_in6 *)it->ifa_addr;
         found = memcmp(&addr->sin6_addr, &a6, sizeof(a6)) == 0;
      }
      if (found) {
         break;
      }
   }
   freeifaddrs(interfaces);
   return found;
}

/* Linux process presence is independent of rrclient connections. A local
 * rrserver owns USB SDR devices even when the client is on IRC or a remote
 * receiver. /proc/<pid>/comm is available without attaching to the server. */
bool rrclient_sdr_local_server_running(void) {
   DIR *proc = opendir("/proc");
   if (!proc) {
      Log(LOG_WARN, "sdr.local", "Cannot inspect /proc for local rrserver: %s", strerror(errno));
      return true; /* Never attach USB if ownership cannot be established. */
   }
   bool running = false;
   struct dirent *entry;
   while ((entry = readdir(proc))) {
      const char *p = entry->d_name;
      if (!*p) {
         continue;
      }
      for (; *p && isdigit((unsigned char)*p); p++)
         ;
      if (*p) {
         continue;
      }
      char path[96], name[48] = {0};
      g_snprintf(path, sizeof(path), "/proc/%s/comm", entry->d_name);
      FILE *file = fopen(path, "r");
      if (!file) {
         continue;
      }
      bool match = fgets(name, sizeof(name), file) && (!strcmp(name, "rrserver\n") || !strcmp(name, "rrserver"));
      fclose(file);
      if (match) {
         running = true;
         break;
      }
   }
   closedir(proc);
   return running;
}

/* Connected local rrprotocol profiles are only for Cluster SDR navigation.
 * Direct USB ownership is governed by process detection above, not login. */
const char *rrclient_sdr_local_server_profile(void) {
   for (unsigned i = 0;; i++) {
      const char *profile = rrclient_connection_iter(i);
      if (!profile) {
         break;
      }
      rrconn_t *conn = rrclient_connection_find(profile);
      if (!conn || !conn->is_ws || !conn->authenticated || rrclient_connection_state(profile) != 1) {
         continue;
      }
      const char *url = rrclient_connection_url(profile);
      rr_server_url_t endpoint;
      if (!url || !rr_server_url_parse(url, &endpoint)) {
         continue;
      }
      /* Identify a usable local rrprotocol profile for requesting slices;
       * external transports must never be mistaken for this profile. */
      if (endpoint.transport != RR_TRANSPORT_WS && endpoint.transport != RR_TRANSPORT_WSS) {
         continue;
      }
      if (local_server_host(endpoint.host)) {
         return profile;
      }
   }
   return NULL;
}
bool rrclient_sdr_local_start(const char *serial, uint32_t center_hz) {
   if (!valid_name(serial, sizeof(local.serial)) || center_hz < 1000000u || center_hz > UINT32_MAX - 1000000u) {
      return false;
   }
   if (rrclient_sdr_local_server_running()) {
      Log(LOG_WARN, "sdr.local", "Local rrserver is running; client RTL-SDR attachment refused (use Cluster SDRs)");
      return false;
   }
   rrclient_sdr_local_stop();
   GError *error = NULL;
   local.directory = g_dir_make_tmp("rustyrig-client-sdr-XXXXXX", &error);
   if (!local.directory) {
      g_clear_error(&error);
      return false;
   }
   local.path = g_build_filename(local.directory, "receiver.sock", NULL);
   if (strlen(local.path) >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
      rrclient_sdr_local_stop();
      return false;
   }
   char center_text[20];
   g_snprintf(center_text, sizeof(center_text), "%u", center_hz);
   const char *program = "bin/rrsdr";
   if (!g_file_test(program, G_FILE_TEST_IS_EXECUTABLE)) {
      program = "/usr/libexec/rustyrig/rrsdr";
   }
   if (!g_file_test(program, G_FILE_TEST_IS_EXECUTABLE)) {
      Log(LOG_WARN, "sdr.local", "rrsdr executable missing: %s", program);
      rrclient_sdr_local_stop();
      return false;
   }
   gchar *argv[] = {(gchar *)program, local.path, (gchar *)serial, center_text, NULL};
   gboolean spawned = g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &local.pid, &error);
   if (!spawned) {
      Log(LOG_WARN, "sdr.local", "Cannot start rrsdr: %s", error ? error->message : "unknown");
      g_clear_error(&error);
      rrclient_sdr_local_stop();
      return false;
   }
   g_strlcpy(local.serial, serial, sizeof(local.serial));
   local.center = center_hz;
   local.waterfall_fd = -1;
   local.waterfall_retry_at_us = 0;
   local.server_check_at_us = 0;
   local.timer = g_timeout_add(10, local_poll_dispatch, NULL);
   event_emit(RRCLIENT_LOCAL_SDR_RF_CHANGED, NULL, NULL);
   Log(LOG_INFO, "sdr.local", "Local rrsdr pid=%ld opened serial %s center %u Hz", (long)local.pid, local.serial, local.center);
   return true;
}
bool rrclient_sdr_local_slice_add(const char *name, uint32_t frequency, const char *mode) {
   if (local.pid <= 0 || !valid_name(name, 32) || !valid_frequency(local.center, frequency) || !valid_mode(mode)) {
      return false;
   }
   for (unsigned i = 0; i < LOCAL_MAX_SLICES; i++) {
      if (local.slices[i].in_use && !strcmp(local.slices[i].name, name)) {
         return false;
      }
   }
   for (unsigned i = 0; i < LOCAL_MAX_SLICES; i++) {
      client_slice_t *slice = &local.slices[i];
      if (slice->in_use) {
         continue;
      }
      g_snprintf(slice->source, sizeof(slice->source), "local.sdr.%s", name);
      rr_pcm_stream_format_t fmt = {.sample_rate_hz = 16000, .channels = 1, .format = RR_PCM_S16LE};
      if (!audio_local_rx_start_format(slice->source, &fmt)) {
         memset(slice, 0, sizeof(*slice));
         slice->fd = -1;
         return false;
      }
      slice->in_use = TRUE;
      slice->fd = -1;
      slice->frequency = frequency;
      g_strlcpy(slice->name, name, sizeof(slice->name));
      g_strlcpy(slice->mode, mode, sizeof(slice->mode));
      local_poll_wake_fast();
      event_emit("client.audio.route.changed", NULL, NULL);
      return true;
   }
   return false;
}
bool rrclient_sdr_local_slice_tune(const char *name, uint32_t frequency, const char *mode) {
   if (!valid_name(name, 32) || !valid_frequency(local.center, frequency) || !valid_mode(mode)) {
      return false;
   }
   for (unsigned i = 0; i < LOCAL_MAX_SLICES; i++) {
      client_slice_t *slice = &local.slices[i];
      if (!slice->in_use || strcmp(slice->name, name)) {
         continue;
      }
      slice->frequency = frequency;
      g_strlcpy(slice->mode, mode, sizeof(slice->mode));
      slice->tuned = FALSE;
      if (slice->fd >= 0 && slice->ready) {
         char cmd[64];
         int length = g_snprintf(cmd, sizeof(cmd), "TUNE %u %s", frequency, mode);
         if (length <= 0 || (size_t)length >= sizeof(cmd) || send(slice->fd, cmd, (size_t)length, MSG_DONTWAIT | MSG_NOSIGNAL) != length) {
            slice_disconnect(slice);
         }
      }
      return true;
   }
   return false;
}
bool rrclient_sdr_local_open(const char *serial, uint32_t center, uint32_t frequency, const char *mode) {
   if (!valid_frequency(center, frequency) || !valid_mode(mode) || !rrclient_sdr_local_start(serial, center)) {
      return false;
   }
   if (rrclient_sdr_local_slice_add("0", frequency, mode)) {
      return true;
   }
   rrclient_sdr_local_stop();
   return false;
}
static bool parse_hz(const char *value, uint32_t *out) {
   if (!value || !*value) {
      return false;
   }
   char *end = NULL;
   errno = 0;
   guint64 hz = g_ascii_strtoull(value, &end, 10);
   if (errno || end == value || *end || hz > UINT32_MAX) {
      return false;
   }
   *out = (uint32_t)hz;
   return true;
}
bool rrclient_sdr_local_cli(int argc, char **args) {
   const char *action = argc > 1 ? args[1] : "status";
   if (!g_ascii_strcasecmp(action, "status") && argc <= 2) {
      ui_print(ui_active_window_name(), "Local rrsdr: %s at %u Hz", local.pid > 0 ? local.serial : "offline", local.center);
      for (unsigned i = 0; i < LOCAL_MAX_SLICES; i++) {
         const client_slice_t *slice = &local.slices[i];
         if (!slice->in_use) {
            continue;
         }
         ui_print(ui_active_window_name(), "  %s: %u Hz %s (%s) -> %s", slice->name, slice->frequency, slice->mode, slice->tuned ? "receiving" : "connecting",
                  slice->source);
      }
      return false;
   }
   if (!g_ascii_strcasecmp(action, "close") && argc == 2) {
      rrclient_sdr_local_stop();
      ui_print(ui_active_window_name(), "Local rrsdr stopped");
      return false;
   }
   if (!g_ascii_strcasecmp(action, "start") && argc == 4) {
      uint32_t center;
      if (parse_hz(args[3], &center) && rrclient_sdr_local_start(args[2], center)) {
         ui_print(ui_active_window_name(), "Started rrsdr; add slices with /sdr slice");
      } else {
         ui_print(ui_active_window_name(), "Could not start local rrsdr");
      }
      return false;
   }
   if (!g_ascii_strcasecmp(action, "open") && argc == 6) {
      uint32_t center, frequency;
      if (parse_hz(args[3], &center) && parse_hz(args[4], &frequency) && rrclient_sdr_local_open(args[2], center, frequency, args[5])) {
         ui_print(ui_active_window_name(), "Local rrsdr and slice 0 started");
      } else {
         ui_print(ui_active_window_name(), "Could not open local RTL-SDR");
      }
      return false;
   }
   if (!g_ascii_strcasecmp(action, "slice") && argc == 5) {
      uint32_t frequency;
      if (parse_hz(args[3], &frequency) && rrclient_sdr_local_slice_add(args[2], frequency, args[4])) {
         ui_print(ui_active_window_name(), "Created PCM source local.sdr.%s", args[2]);
      } else {
         ui_print(ui_active_window_name(), "Could not add local SDR slice");
      }
      return false;
   }
   if (!g_ascii_strcasecmp(action, "tune") && argc == 5) {
      uint32_t frequency;
      if (!parse_hz(args[3], &frequency) || !rrclient_sdr_local_slice_tune(args[2], frequency, args[4])) {
         ui_print(ui_active_window_name(), "Unable to retune slice %s (check center passband)", args[2]);
      }
      return false;
   }
   if (!g_ascii_strcasecmp(action, "remove") && argc == 3) {
      if (!rrclient_sdr_local_slice_remove(args[2])) {
         ui_print(ui_active_window_name(), "Unknown SDR slice %s", args[2]);
      }
      return false;
   }
   ui_print(ui_active_window_name(), "Usage: /sdr start SERIAL CENTER_HZ | /sdr slice NAME FREQ_HZ AM|NFM | /sdr tune NAME FREQ_HZ AM|NFM");
   ui_print(ui_active_window_name(), "       /sdr open SERIAL CENTER_HZ FREQ_HZ AM|NFM | status | remove NAME | close");
   return false;
}
