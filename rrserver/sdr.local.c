// SPDX-License-Identifier: GPL-2.0-only
/* Locally attached RTL-SDRs are RX-only, independently supervised workers.
 * One receiver owns one USB stick and one first-class 16 kHz PCM slice.
 * No SDR path invokes rig control, CAT or PTT.
 */
#include "build_config.h"
#include "sdr.local.h"
#include "audio.routing.h"
#include <rrbridge/spectrum.row.h>
#include <rrserver/cfg.rig.h>
#include <rrserver/media.h>
#include <librrprotocol/ws.mediachan.h>
#include <rrserver/database.h>
#include <rrserver/globalstate.h>
#include <rrserver/rig.registry.h>
#include <librustyaxe/core.h>
#include <glib.h>
#include <sqlite3.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define SDR_MAX 8u
#define SDR_RETRY_US (10 * G_USEC_PER_SEC)
typedef struct {
   struct rr_server_sdr_config config;
   GPid pid;
   int fd;
   int waterfall_fd;
   bool waterfall_ready, waterfall_enabled;
   bool ready, tuned, tune_pending, tune_queued, tuned_before_pending;
   uint32_t pending_hz, queued_hz;
   char pending_mode[8], queued_mode[8];
   gint64 retry_at;
   bool hardware_missing, ephemeral;
   char socket_path[108];
   char source_name[64];
} sdr_worker_t;
static sdr_worker_t workers[SDR_MAX];
static unsigned worker_count;
static gchar *socket_dir;
static bool initialized;
extern struct GlobalState rig;
extern bool rr_relay_catalog_dirty;

/* The global site catalog and the server Add chooser share one USB
 * inventory; no second, UI-private discovery list or guessed USB paths. */
static GPtrArray *sdr_devices;
static gint64 sdr_inventory_deadline;
static gchar *sdr_inventory_path;
static char sdr_inventory_error[256];
static bool sdr_inventory_logged;

static gchar *sdr_executable(void) {
   const char *configured = cfg_get("sdr.rrsdr.path");
   if (configured && *configured && strcmp(configured, "rrsdr")) {
      return g_strdup(configured);
   }
   if (g_file_test("bin/rrsdr", G_FILE_TEST_IS_EXECUTABLE)) {
      return g_strdup("bin/rrsdr");
   }
   if (g_file_test("/usr/libexec/rustyrig/rrsdr", G_FILE_TEST_IS_EXECUTABLE)) {
      return g_strdup("/usr/libexec/rustyrig/rrsdr");
   }
   gchar *on_path = g_find_program_in_path("rrsdr");
   return on_path ? on_path : g_strdup("/usr/libexec/rustyrig/rrsdr");
}

/* Stable enough for change-only inventory logging; skip rescans with the
 * same index, serial, manufacturer and product. */
static char *sdr_inventory_signature(void) {
   GString *signature = g_string_new(NULL);
   for (guint i = 0; sdr_devices && i < sdr_devices->len; i++) {
      const rrserver_sdr_device_t *d = g_ptr_array_index(sdr_devices, i);
      g_string_append_printf(signature, "%u\t%s\t%s\t%s\n", d->index, d->serial, d->manufacturer, d->product);
   }
   return g_string_free(signature, FALSE);
}

static bool sdr_scan_devices(void) {
   gchar *path = sdr_executable();
   if (sdr_devices && sdr_inventory_path && !strcmp(sdr_inventory_path, path) && g_get_monotonic_time() < sdr_inventory_deadline) {
      g_free(path);
      return !sdr_inventory_error[0];
   }
   char *before = sdr_inventory_signature();
   if (!sdr_devices) {
      sdr_devices = g_ptr_array_new_with_free_func(g_free);
   } else {
      g_ptr_array_set_size(sdr_devices, 0);
   }
   g_free(sdr_inventory_path);
   sdr_inventory_path = path;
   sdr_inventory_error[0] = 0;
   /* Only explicit rescans and relevant hotplug events invalidate cache.
    * Avoid spawning rrsdr on periodic catalog refreshes. */
   sdr_inventory_deadline = G_MAXINT64;
   if (strchr(path, '/') && !g_file_test(path, G_FILE_TEST_IS_EXECUTABLE)) {
      g_snprintf(sdr_inventory_error, sizeof(sdr_inventory_error), "rrsdr helper missing or not executable: %s", path);
      g_free(before);
      return false;
   }
   gchar *argv[] = {path, (gchar *)"--list", NULL};
   gchar *out = NULL, *err = NULL;
   gint status = 0;
   GError *spawn_error = NULL;
   gboolean ok = g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, &err, &status, &spawn_error);
   if (!ok || !g_spawn_check_wait_status(status, NULL)) {
      const char *detail = spawn_error ? spawn_error->message : err && *err ? g_strstrip(err) : "rrsdr --list failed";
      g_snprintf(sdr_inventory_error, sizeof(sdr_inventory_error), "rrsdr --list: %s", detail);
      g_clear_error(&spawn_error);
      g_free(out);
      g_free(err);
      g_free(before);
      return false;
   }
   g_clear_error(&spawn_error);
   gchar **lines = g_strsplit(out ? out : "", "\n", 65);
   for (unsigned i = 0; lines && lines[i] && sdr_devices->len < 64; i++) {
      if (!*lines[i] || strlen(lines[i]) > 1024) {
         continue;
      }
      gchar **cols = g_strsplit(lines[i], "\t", 4);
      if (cols && g_strv_length(cols) == 4) {
         char *end = NULL;
         errno = 0;
         unsigned long index = strtoul(cols[0], &end, 10);
         bool serial_ok = cols[1][0] && strlen(cols[1]) < 128;
         for (const unsigned char *ch = (const unsigned char *)cols[1]; serial_ok && *ch; ch++) {
            if (*ch < 33 || *ch > 126) {
               serial_ok = false;
            }
         }
         if (!errno && end != cols[0] && !*end && index <= UINT32_MAX && serial_ok) {
            rrserver_sdr_device_t *device = g_new0(rrserver_sdr_device_t, 1);
            device->index = (unsigned)index;
            g_strlcpy(device->serial, cols[1], sizeof(device->serial));
            g_strlcpy(device->manufacturer, cols[2], sizeof(device->manufacturer));
            g_strlcpy(device->product, cols[3], sizeof(device->product));
            g_ptr_array_add(sdr_devices, device);
         }
      }
      g_strfreev(cols);
   }
   g_strfreev(lines);
   char *after = sdr_inventory_signature();
   if (!sdr_inventory_logged || g_strcmp0(before, after)) {
      sdr_inventory_logged = true;
      Log(LOG_INFO, "sdr.local", "RTL-SDR USB inventory (%s): %u device(s)", path, sdr_devices->len);
      for (guint i = 0; i < sdr_devices->len; i++) {
         const rrserver_sdr_device_t *d = g_ptr_array_index(sdr_devices, i);
         Log(LOG_INFO, "sdr.local", "  receiver index=%u serial=%s manufacturer=%s model=%s", d->index, d->serial, d->manufacturer, d->product);
      }
   }
   g_free(after);
   g_free(before);
   if (!sdr_devices->len && out && *out) {
      Log(LOG_WARN, "sdr.local", "rrsdr --list returned output but no valid tab-separated device records");
   }
   g_free(out);
   g_free(err);
   return true;
}

bool rrserver_sdr_local_devices_foreach(rrserver_sdr_device_visit_fn visit, void *user, char *error, unsigned error_length) {
   bool ok = sdr_scan_devices();
   if (error && error_length) {
      g_strlcpy(error, sdr_inventory_error, error_length);
   }
   if (!ok) {
      return false;
   }
   for (guint i = 0; visit && sdr_devices && i < sdr_devices->len; i++) {
      if (visit(g_ptr_array_index(sdr_devices, i), user)) {
         break;
      }
   }
   return true;
}

bool rrserver_sdr_local_devices_rescan(char *error, unsigned error_length) {
   sdr_inventory_deadline = 0;
   return rrserver_sdr_local_devices_foreach(NULL, NULL, error, error_length);
}

/* Consult the same authoritative USB inventory used by hotplug and the
 * catalog. Never interpret an unknown/failed scan as permission to spawn. */
static bool sdr_serial_available(const char *serial) {
   if (!serial || !*serial || !sdr_scan_devices()) {
      return false;
   }
   for (guint i = 0; sdr_devices && i < sdr_devices->len; i++) {
      const rrserver_sdr_device_t *device = g_ptr_array_index(sdr_devices, i);
      if (!strcmp(device->serial, serial)) {
         return true;
      }
   }
   return false;
}

static bool valid_token(const char *v, size_t max) {
   if (!v || !*v || strlen(v) > max) {
      return false;
   }
   for (const unsigned char *p = (const unsigned char *)v; *p; p++) {
      if (!g_ascii_isalnum(*p) && *p != '_' && *p != '-') {
         return false;
      }
   }
   return true;
}
/* A device named sdr0 gets its default slice0; explicit sdr0.sliceN
 * names select additional independent demodulators on the same USB owner. */
static bool valid_slice_name(const char *name) {
   if (valid_token(name, 31)) {
      return true;
   }
   if (!name) {
      return false;
   }
   const char *suffix = strstr(name, ".slice");
   if (!suffix || suffix == name || strchr(suffix + 1, '.')) {
      return false;
   }
   char base[32];
   size_t length = (size_t)(suffix - name);
   if (length >= sizeof(base)) {
      return false;
   }
   memcpy(base, name, length);
   base[length] = 0;
   if (!valid_token(base, 31)) {
      return false;
   }
   const char *digits = suffix + 6;
   if (!*digits || (digits[0] == '0' && digits[1])) {
      return false;
   }
   char *end = NULL;
   errno = 0;
   unsigned long index = strtoul(digits, &end, 10);
   return !errno && end != digits && !*end && index > 0 && index < 8;
}
static void sdr_slice_name(char *out, size_t capacity, const char *name) {
   g_snprintf(out, capacity, strstr(name, ".slice") ? "%s" : "%s.slice0", name);
}
/* Device identity strips .sliceN: all software DDC slices share the
 * physical capture's RF span, regardless of audio subscription. */
static void sdr_device_base(const char *name, char base[32]) {
   const char *suffix = name ? strstr(name, ".slice") : NULL;
   size_t n = name ? (suffix ? (size_t)(suffix - name) : strlen(name)) : 0;
   if (n >= 32) {
      n = 31;
   }
   if (n) {
      memcpy(base, name, n);
   }
   base[n] = 0;
}
bool rrserver_sdr_local_waterfall_room(const char *waterfall_name, const char *joined_rooms, char *room, size_t capacity) {
   if (!waterfall_name || !joined_rooms || !room || capacity < 14) {
      return false;
   }
   size_t len = strlen(waterfall_name);
   const char *suffix = ".waterfall";
   size_t suffix_len = strlen(suffix);
   if (len <= suffix_len || strcmp(waterfall_name + len - suffix_len, suffix)) {
      return false;
   }
   char base[32];
   if (len - suffix_len >= sizeof(base)) {
      return false;
   }
   memcpy(base, waterfall_name, len - suffix_len);
   base[len - suffix_len] = 0;
   gchar **joined = g_strsplit(joined_rooms, ",", -1);
   bool found = false;
   for (unsigned i = 0; i < worker_count && !found; i++) {
      char device[32];
      sdr_device_base(workers[i].config.name, device);
      if (strcmp(device, base)) {
         continue;
      }
      char slice_room[128];
      g_snprintf(slice_room, sizeof(slice_room), "#sdr-%08x", g_str_hash(workers[i].source_name));
      for (unsigned j = 0; joined && joined[j]; j++) {
         if (!g_ascii_strcasecmp(g_strstrip(joined[j]), slice_room)) {
            g_strlcpy(room, slice_room, capacity);
            found = true;
            break;
         }
      }
   }
   g_strfreev(joined);
   return found;
}
static bool valid_serial(const char *v) {
   if (!v || !*v || strlen(v) > 127) {
      return false;
   }
   for (const unsigned char *p = (const unsigned char *)v; *p; p++) {
      if (*p < 33 || *p > 126) {
         return false;
      }
   }
   return true;
}
static bool valid_config(const struct rr_server_sdr_config *c) {
   if (!c || !valid_slice_name(c->name) || !valid_serial(c->serial) || (strcmp(c->mode, "AM") && strcmp(c->mode, "NFM")) || c->center_hz < 1000000u ||
       c->center_hz > UINT32_MAX - 1000000u || c->tune_hz < 1000000u || (int64_t)c->tune_hz - (int64_t)c->center_hz < -1000000 ||
       (int64_t)c->tune_hz - (int64_t)c->center_hz > 1000000 || c->ppm < -1000 || c->ppm > 1000 || c->gain_tenths < -1 || c->gain_tenths > 1000) {
      return false;
   }
   return true;
}
/* One rrsdr process owns the USB device; each configured slice opens a
 * separate seqpacket connection and has its own PCM/codec/media endpoint. */
static sdr_worker_t *sdr_owner(const sdr_worker_t *slice) {
   for (unsigned i = 0; i < worker_count; i++) {
      sdr_worker_t *candidate = &workers[i];
      if (candidate != slice && candidate->pid > 0 && !strcmp(candidate->config.serial, slice->config.serial)) {
         return candidate;
      }
   }
   return NULL;
}
static void stop_worker(sdr_worker_t *w) {
   if (w->waterfall_fd >= 0) {
      close(w->waterfall_fd);
      w->waterfall_fd = -1;
   }
   w->waterfall_ready = w->waterfall_enabled = false;
   if (w->fd >= 0) {
      close(w->fd);
      w->fd = -1;
   }
   w->ready = w->tuned = w->tune_pending = w->tune_queued = false;
   if (w->pid > 0) {
      int status = 0;
      kill(w->pid, SIGTERM);
      bool exited = false;
      for (unsigned i = 0; i < 40; i++) {
         pid_t rc = waitpid(w->pid, &status, WNOHANG);
         if (rc == w->pid || (rc < 0 && errno == ECHILD)) {
            exited = true;
            break;
         }
         g_usleep(25000);
      }
      if (!exited) {
         kill(w->pid, SIGKILL);
         (void)waitpid(w->pid, &status, 0);
      }
      g_spawn_close_pid(w->pid);
      w->pid = 0;
   }
   /* Secondary slice sockets are owned by the physical worker. */
   if (w->pid == 0 && w->socket_path[0]) {
      gboolean another = false;
      for (unsigned i = 0; i < worker_count; i++) {
         if (&workers[i] != w && workers[i].pid > 0 && !strcmp(workers[i].socket_path, w->socket_path)) {
            another = true;
            break;
         }
      }
      if (!another) {
         unlink(w->socket_path);
      }
   }
}
static bool start_worker(sdr_worker_t *w) {
   if (!socket_dir || !*socket_dir) {
      return false;
   }
   sdr_worker_t *owner = sdr_owner(w);
   if (owner) {
      /* Existing physical process: no second USB handle or extra IQ stream. */
      g_strlcpy(w->socket_path, owner->socket_path, sizeof(w->socket_path));
      w->retry_at = owner->retry_at;
      w->hardware_missing = false;
      return true;
   }
   if (!sdr_serial_available(w->config.serial)) {
      if (!w->hardware_missing) {
         Log(LOG_WARN, "sdr.local", "SDR %s serial=%s unavailable; suspending worker until USB inventory restores it", w->config.name, w->config.serial);
      }
      w->hardware_missing = true;
      return false;
   }
   if (w->hardware_missing) {
      Log(LOG_INFO, "sdr.local", "SDR %s serial=%s detected again; resuming worker", w->config.name, w->config.serial);
      w->hardware_missing = false;
   }
   g_snprintf(w->socket_path, sizeof(w->socket_path), "%s/%s.sock", socket_dir, w->config.name);
   if (strlen(w->socket_path) >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
      return false;
   }
   unlink(w->socket_path);
   gchar *path = sdr_executable();
   if (!g_file_test(path, G_FILE_TEST_IS_EXECUTABLE) && strchr(path, '/')) {
      Log(LOG_WARN, "sdr.local", "rrsdr executable missing: %s", path);
      g_free(path);
      return false;
   }
   char center[20], ppm[16], gain[16];
   g_snprintf(center, sizeof(center), "%u", w->config.center_hz);
   g_snprintf(ppm, sizeof(ppm), "%d", w->config.ppm);
   g_snprintf(gain, sizeof(gain), "%d", w->config.gain_tenths);
   gchar *argv[] = {(gchar *)path, w->socket_path, w->config.serial, center, ppm, gain, NULL};
   /* The physical worker announces server priority before opening USB.
    * An already-running client worker yields its serial-specific lock. */
   /* g_environ_setenv() takes ownership of env, including when it
    * reallocates the vector. Only the returned vector may be freed.
    * Freeing env here aborts on RTL-SDR hotplug/restart (invalid pointer). */
   gchar **server_env = g_environ_setenv(g_get_environ(), "RRSDR_OWNER_ROLE", "server", TRUE);
   GError *error = NULL;
   bool ok = g_spawn_async(NULL, argv, server_env, G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &w->pid, &error);
   g_strfreev(server_env);
   g_free(path);
   if (!ok) {
      Log(LOG_WARN, "sdr.local", "Failed to spawn rrsdr for %s: %s", w->config.name, error ? error->message : "unknown error");
      g_clear_error(&error);
      w->pid = 0;
      return false;
   }
   w->ready = w->tuned = w->tune_pending = w->tune_queued = false;
   w->waterfall_fd = -1;
   w->waterfall_ready = w->waterfall_enabled = false;
   w->retry_at = g_get_monotonic_time() + SDR_RETRY_US;
   Log(LOG_INFO, "sdr.local", "Started rrsdr %s serial=%s center=%u pid=%ld", w->config.name, w->config.serial, w->config.center_hz, (long)w->pid);
   return true;
}
static void connect_worker(sdr_worker_t *w) {
   struct sockaddr_un addr = {.sun_family = AF_UNIX};
   g_strlcpy(addr.sun_path, w->socket_path, sizeof(addr.sun_path));
   int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
   if (fd < 0) {
      return;
   }
   if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
      close(fd);
      return;
   }
   w->fd = fd;
}
static void sdr_store_tuning(const sdr_worker_t *w) {
   sqlite3 *db = rr_server_config_db();
   sqlite3_stmt *stmt = NULL;
   if (db && sqlite3_prepare_v2(db, "UPDATE server_sdr_receivers SET tune_hz=?1, mode=?2 WHERE name=?3", -1, &stmt, NULL) == SQLITE_OK) {
      sqlite3_bind_int64(stmt, 1, w->config.tune_hz);
      sqlite3_bind_text(stmt, 2, w->config.mode, -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(stmt, 3, w->config.name, -1, SQLITE_TRANSIENT);
      if (sqlite3_step(stmt) != SQLITE_DONE) {
         Log(LOG_WARN, "sdr.local", "Failed to persist SDR tune %s", w->source_name);
      }
   }
   sqlite3_finalize(stmt);
}
static bool sdr_send_queued_tune(sdr_worker_t *w) {
   if (!w->tune_queued || w->tune_pending || w->fd < 0 || !w->ready) {
      return false;
   }
   char command[64];
   g_snprintf(command, sizeof(command), "TUNE %u %s", w->queued_hz, w->queued_mode);
   if (send(w->fd, command, strlen(command), MSG_DONTWAIT | MSG_NOSIGNAL) < 0) {
      return false;
   }
   w->pending_hz = w->queued_hz;
   g_strlcpy(w->pending_mode, w->queued_mode, sizeof(w->pending_mode));
   w->tune_queued = false;
   w->tune_pending = true;
   w->tuned_before_pending = w->tuned;
   w->tuned = false;
   return true;
}
static void consume_worker(sdr_worker_t *w) {
   if (w->fd < 0) {
      return;
   }
   for (unsigned i = 0; i < 32; i++) {
      uint8_t record[2048];
      ssize_t n = recv(w->fd, record, sizeof(record), MSG_DONTWAIT);
      if (n <= 0) {
         if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
            break;
         }
         close(w->fd);
         w->fd = -1;
         w->ready = w->tuned = w->tune_pending = w->tune_queued = false;
         break;
      }
      if (record[0] == 'R') {
         if (n >= 7 && !memcmp(record, "R READY", 7)) {
            w->ready = true;
            char cmd[64];
            g_snprintf(cmd, sizeof(cmd), "TUNE %u %s", w->config.tune_hz, w->config.mode);
            if (send(w->fd, cmd, strlen(cmd), MSG_DONTWAIT | MSG_NOSIGNAL) < 0) {
               close(w->fd);
               w->fd = -1;
               w->ready = false;
            }
         } else if (n >= 4 && !memcmp(record, "R OK", 4)) {
            w->tuned = true;
            if (w->tune_pending) {
               w->config.tune_hz = w->pending_hz;
               g_strlcpy(w->config.mode, w->pending_mode, sizeof(w->config.mode));
               w->tune_pending = false;
               sdr_store_tuning(w);
            }
            /* Only acknowledged values update every listener's VFO. */
            media_send_available_all(NULL);
            (void)sdr_send_queued_tune(w);
         } else if (n >= 9 && !memcmp(record, "R INVALID", 9)) {
            Log(LOG_WARN, "sdr.local", "SDR %s rejected requested slice", w->config.name);
            if (w->tune_pending) {
               w->tuned = w->tuned_before_pending;
            } else {
               w->tuned = false;
            }
            w->tune_pending = false;
            media_send_available_all(NULL);
            (void)sdr_send_queued_tune(w);
         }
      } else if (record[0] == 'P' && w->tuned && n > 1 && ((n - 1) & 1) == 0) {
         /* rrsdr's seqpacket record holds one mono 16kHz PCM slice.
          * It flows through the normal graph source with explicit edges,
          * never through CAT, serial data, or physical PTT. */
         rrserver_media_sdr_push(w->source_name, record + 1, (size_t)n - 1);
      }
   }
}
/* Subscriber-driven extra socket to the same physical rrsdr worker.
 * Never open one waterfall socket per virtual audio slice. */
static void sdr_waterfall_disconnect(sdr_worker_t *w) {
   if (w->waterfall_fd >= 0) {
      close(w->waterfall_fd);
   }
   w->waterfall_fd = -1;
   w->waterfall_ready = w->waterfall_enabled = false;
}
static void sdr_waterfall_poll(sdr_worker_t *w) {
   if (w->pid <= 0 || !w->socket_path[0]) {
      sdr_waterfall_disconnect(w);
      return;
   }
   char base[32];
   sdr_device_base(w->config.name, base);
   bool wanted = rrserver_media_sdr_waterfall_requested(base);
   if (!wanted) {
      sdr_waterfall_disconnect(w);
      return;
   }
   if (w->waterfall_fd < 0) {
      struct sockaddr_un addr = {.sun_family = AF_UNIX};
      g_strlcpy(addr.sun_path, w->socket_path, sizeof(addr.sun_path));
      int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
      if (fd < 0) {
         return;
      }
      if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
         close(fd);
         return;
      }
      w->waterfall_fd = fd;
   }
   for (unsigned i = 0; i < 16; i++) {
      uint8_t packet[1 + sizeof(rr_bridge_spectrum_row)];
      ssize_t n = recv(w->waterfall_fd, packet, sizeof(packet), MSG_DONTWAIT | MSG_TRUNC);
      if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
         break;
      }
      if (n <= 0 || (size_t)n > sizeof(packet)) {
         sdr_waterfall_disconnect(w);
         break;
      }
      if (packet[0] == 'R') {
         if (n >= 7 && !memcmp(packet, "R READY", 7)) {
            w->waterfall_ready = true;
            const char *cmd = "WATERFALL ON";
            if (send(w->waterfall_fd, cmd, strlen(cmd), MSG_DONTWAIT | MSG_NOSIGNAL) != (ssize_t)strlen(cmd)) {
               sdr_waterfall_disconnect(w);
               break;
            }
         } else if (n >= 4 && !memcmp(packet, "R OK", 4)) {
            w->waterfall_enabled = true;
         } else {
            sdr_waterfall_disconnect(w);
            break;
         }
      } else if (packet[0] == 'W' && w->waterfall_enabled && n == (ssize_t)(1 + sizeof(rr_bridge_spectrum_row))) {
         rr_bridge_spectrum_row row;
         memcpy(&row, packet + 1, sizeof(row));
         if (rr_bridge_spectrum_valid(&row)) {
            rrserver_media_sdr_waterfall_push(base, &row);
         }
      } else {
         sdr_waterfall_disconnect(w);
         break;
      }
   }
}
/* Control graph: a saved VFO_OUT -> slice FREQ_IN wire follows an
 * observed rig VFO frequency. The receiver remains RX-only, and no CAT
 * write or PTT command is ever sent to the source rig. */
static void sdr_follow_frequency_wire(sdr_worker_t *slice) {
   if (!slice || !slice->ready || slice->fd < 0 || !rig.rigs) {
      return;
   }
   char rig_uuid[64];
   if (!rrserver_audio_routing_sdr_frequency_source(slice->source_name, rig_uuid, sizeof(rig_uuid))) {
      return;
   }
   rr_server_rig_t *radio = rr_rig_registry_find_uuid(rig.rigs, rig_uuid);
   if (!radio) {
      return;
   }
   rr_server_vfo_t *vfo = rr_server_vfo_find_alias(radio, "A");
   rr_property_snapshot_t observed = {0};
   if (!vfo || !rr_vfo_property_read(vfo, RR_PROP_VFO_FREQUENCY, &observed) || !observed.known || !observed.available) {
      return;
   }
   /* Keep unsigned conversion and the hardware center bound explicit.
    * An invalid input silently leaves the last accepted slice state. */
   const int64_t frequency = observed.value.l;
   if (frequency < 1000000 || frequency > UINT32_MAX || frequency - (int64_t)slice->config.center_hz < -1000000 ||
       frequency - (int64_t)slice->config.center_hz > 1000000) {
      return;
   }
   if (slice->tune_queued && slice->queued_hz == (uint32_t)frequency) {
      return;
   }
   if (slice->tune_pending && slice->pending_hz == (uint32_t)frequency) {
      return;
   }
   if (!slice->tune_pending && !slice->tune_queued && slice->config.tune_hz == (uint32_t)frequency) {
      return;
   }
   char error[128] = {0};
   (void)rrserver_sdr_local_tune(slice->source_name, (uint32_t)frequency, NULL, error, sizeof(error));
}
/* MODE_OUT is observational, just like VFO_OUT. Only AM/NFM are
 * implemented by rrsdr: never map a transmit-mode/PPT signal into it. */
static void sdr_follow_mode_wire(sdr_worker_t *slice) {
   if (!slice || !slice->ready || slice->fd < 0 || !rig.rigs) {
      return;
   }
   char rig_uuid[64];
   if (!rrserver_audio_routing_sdr_mode_source(slice->source_name, rig_uuid, sizeof(rig_uuid))) {
      return;
   }
   rr_server_rig_t *radio = rr_rig_registry_find_uuid(rig.rigs, rig_uuid);
   rr_server_vfo_t *vfo = radio ? rr_server_vfo_find_alias(radio, "A") : NULL;
   rr_property_snapshot_t observed = {0};
   if (!vfo || !rr_vfo_property_read(vfo, RR_PROP_VFO_MODE, &observed) || !observed.known || !observed.available || !observed.value.s) {
      return;
   }
   const char *mode = observed.value.s;
   if (!strcmp(mode, "FM")) {
      mode = "NFM";
   }
   if (strcmp(mode, "AM") && strcmp(mode, "NFM")) {
      return;
   }
   const char *effective = slice->tune_queued ? slice->queued_mode : slice->tune_pending ? slice->pending_mode : slice->config.mode;
   if (!strcmp(effective, mode)) {
      return;
   }
   uint32_t frequency = slice->tune_queued ? slice->queued_hz : slice->tune_pending ? slice->pending_hz : slice->config.tune_hz;
   char error[128] = {0};
   (void)rrserver_sdr_local_tune(slice->source_name, frequency, mode, error, sizeof(error));
}
void rrserver_sdr_local_poll(void) {
   if (!initialized) {
      return;
   }
   for (unsigned i = 0; i < worker_count; i++) {
      sdr_worker_t *w = &workers[i];
      sdr_follow_frequency_wire(w);
      sdr_follow_mode_wire(w);
      if (w->pid > 0) {
         int status = 0;
         pid_t rc = waitpid(w->pid, &status, WNOHANG);
         if (rc == w->pid || (rc < 0 && errno == ECHILD)) {
            if (w->fd >= 0) {
               close(w->fd);
               w->fd = -1;
            }
            sdr_waterfall_disconnect(w);
            g_spawn_close_pid(w->pid);
            w->pid = 0;
            w->ready = w->tuned = false;
            /* An rrsdr process can exit because its USB stick vanished.
             * Force one inventory reconciliation immediately, rather than
             * spawning a known-missing device every ten seconds. */
            char scan_error[256] = {0};
            (void)rrserver_sdr_local_devices_rescan(scan_error, sizeof(scan_error));
            if (!sdr_serial_available(w->config.serial)) {
               if (!w->hardware_missing) {
                  Log(LOG_WARN, "sdr.local", "SDR %s worker exited; USB serial %s absent; waiting for hotplug", w->config.name, w->config.serial);
               }
               w->hardware_missing = true;
            } else {
               Log(LOG_WARN, "sdr.local", "SDR %s worker exited; will retry", w->config.name);
            }
            w->retry_at = g_get_monotonic_time() + SDR_RETRY_US;
         }
      }
      if (w->pid <= 0 && sdr_owner(w)) {
         sdr_worker_t *owner = sdr_owner(w);
         g_strlcpy(w->socket_path, owner->socket_path, sizeof(w->socket_path));
         if (w->fd < 0) {
            connect_worker(w);
         }
         consume_worker(w);
         (void)sdr_send_queued_tune(w);
      } else if (w->pid <= 0) {
         if (g_get_monotonic_time() >= w->retry_at && !start_worker(w)) {
            w->retry_at = g_get_monotonic_time() + SDR_RETRY_US;
         }
      } else {
         if (w->fd < 0) {
            connect_worker(w);
         }
         consume_worker(w);
         (void)sdr_send_queued_tune(w);
      }
   }
   /* Exactly one stream per physical capture. Secondary slices have pid=0. */
   for (unsigned i = 0; i < worker_count; i++) {
      if (workers[i].pid > 0) {
         sdr_waterfall_poll(&workers[i]);
      }
   }
}
static bool ensure_schema(sqlite3 *db) {
   return db && sqlite3_exec(db,
                             "CREATE TABLE IF NOT EXISTS server_sdr_receivers("
                             "name TEXT PRIMARY KEY,serial TEXT NOT NULL,"
                             "rig_alias TEXT NOT NULL,center_hz INTEGER NOT NULL,"
                             "tune_hz INTEGER NOT NULL,mode TEXT NOT NULL,"
                             "ppm INTEGER NOT NULL,gain INTEGER NOT NULL)",
                             NULL, NULL, NULL) == SQLITE_OK;
}
bool rrserver_sdr_local_init(void) {
   if (initialized) {
      return true;
   }
   /* Detect USB hardware at startup, before local mesh catalog publication.
    * A missing dongle is not a server initialization failure. */
   char scan_error[256] = {0};
   if (rrserver_sdr_local_devices_rescan(scan_error, sizeof(scan_error))) {
      /* sdr_scan_devices logs the initial inventory, with device details. */
   } else {
      Log(LOG_WARN, "sdr.local", "Startup RTL-SDR discovery: %s", scan_error);
   }
   sqlite3 *db = rr_server_config_db();
   if (!ensure_schema(db)) {
      return false;
   }
   GError *error = NULL;
   socket_dir = g_dir_make_tmp("rustyrig-rrsdr-XXXXXX", &error);
   if (!socket_dir) {
      Log(LOG_WARN, "sdr.local", "Cannot create private SDR socket directory: %s", error ? error->message : "unknown");
      g_clear_error(&error);
      return false;
   }
   initialized = true;
   sqlite3_stmt *stmt = NULL;
   if (sqlite3_prepare_v2(db,
                          "SELECT name,serial,rig_alias,center_hz,tune_hz,mode,ppm,gain "
                          "FROM server_sdr_receivers ORDER BY name",
                          -1, &stmt, NULL) != SQLITE_OK) {
      return false;
   }
   while (sqlite3_step(stmt) == SQLITE_ROW && worker_count < SDR_MAX) {
      struct rr_server_sdr_config config = {0};
      g_strlcpy(config.name, (const char *)sqlite3_column_text(stmt, 0), sizeof(config.name));
      g_strlcpy(config.serial, (const char *)sqlite3_column_text(stmt, 1), sizeof(config.serial));
      g_strlcpy(config.rig_alias, (const char *)sqlite3_column_text(stmt, 2), sizeof(config.rig_alias));
      config.center_hz = (uint32_t)sqlite3_column_int64(stmt, 3);
      config.tune_hz = (uint32_t)sqlite3_column_int64(stmt, 4);
      g_strlcpy(config.mode, (const char *)sqlite3_column_text(stmt, 5), sizeof(config.mode));
      config.ppm = sqlite3_column_int(stmt, 6);
      config.gain_tenths = sqlite3_column_int(stmt, 7);
      if (!valid_config(&config)) {
         continue;
      }
      bool duplicate_owner = false;
      char new_base[32];
      sdr_device_base(config.name, new_base);
      for (unsigned j = 0; j < worker_count; j++) {
         char old_base[32];
         sdr_device_base(workers[j].config.name, old_base);
         if ((!strcmp(workers[j].config.serial, config.serial) && strcmp(new_base, old_base)) ||
             (strcmp(workers[j].config.serial, config.serial) && !strcmp(new_base, old_base))) {
            duplicate_owner = true;
            break;
         }
      }
      if (duplicate_owner) {
         Log(LOG_WARN, "sdr.local", "Skipping %s: conflicting physical SDR waterfall owner", config.name);
         continue;
      }
      sdr_worker_t *w = &workers[worker_count++];
      w->config = config;
      w->fd = -1;
      w->waterfall_fd = -1;
      sdr_slice_name(w->source_name, sizeof(w->source_name), config.name);
      if (!rrserver_media_sdr_register(w->source_name)) {
         Log(LOG_WARN, "sdr.local", "Unable to provision independent RX channel %s", w->source_name);
         worker_count--;
         memset(w, 0, sizeof(*w));
         continue;
      }
      char base[32], room[128];
      sdr_device_base(config.name, base);
      g_snprintf(room, sizeof(room), "#sdr-%08x", g_str_hash(w->source_name));
      if (!rrserver_media_sdr_waterfall_register(base, room)) {
         Log(LOG_WARN, "sdr.local", "Cannot provision RF waterfall for %s", base);
      }
      start_worker(w);
   }
   sqlite3_finalize(stmt);
   return true;
}
bool rrserver_sdr_local_configure(const struct rr_server_sdr_config *config, char *error, unsigned error_length) {
   if (!initialized || !valid_config(config)) {
      g_strlcpy(error, "Invalid SDR configuration", error_length);
      return false;
   }
   /* Each SDR slice owns its RX mixer and network channel. Never bind it
    * to a physical rig's audio mixer or media identity. */
   unsigned index = 0;
   while (index < worker_count && strcmp(workers[index].config.name, config->name)) {
      index++;
   }
   if (index == worker_count && worker_count == SDR_MAX) {
      g_strlcpy(error, "Maximum of 8 local SDR devices", error_length);
      return false;
   }
   for (unsigned i = 0; i < worker_count; i++) {
      const struct rr_server_sdr_config *existing = &workers[i].config;
      if (i == index) {
         continue;
      }
      char old_base[32], new_base[32];
      sdr_device_base(existing->name, old_base);
      sdr_device_base(config->name, new_base);
      if ((!strcmp(existing->serial, config->serial) && strcmp(old_base, new_base)) ||
          (strcmp(existing->serial, config->serial) && !strcmp(old_base, new_base))) {
         g_strlcpy(error, "One physical SDR must use one base name (sdrN) and its .sliceN children", error_length);
         return false;
      }
      if (strcmp(existing->serial, config->serial)) {
         continue;
      }
      if (existing->center_hz != config->center_hz || existing->ppm != config->ppm || existing->gain_tenths != config->gain_tenths) {
         g_strlcpy(error,
                   "Slices sharing a USB receiver must use the same hardware "
                   "center frequency, PPM and tuner gain",
                   error_length);
         return false;
      }
   }
   sqlite3 *db = rr_server_config_db();
   if (!ensure_schema(db)) {
      g_strlcpy(error, "SDR configuration database unavailable", error_length);
      return false;
   }
   char slice_name[64];
   sdr_slice_name(slice_name, sizeof(slice_name), config->name);
   if (!rrserver_media_sdr_register(slice_name)) {
      g_strlcpy(error, "Cannot provision dedicated SDR RX media channel", error_length);
      return false;
   }
   sqlite3_stmt *stmt = NULL;
   if (sqlite3_prepare_v2(db,
                          "INSERT INTO server_sdr_receivers(name,serial,rig_alias,center_hz,"
                          "tune_hz,mode,ppm,gain) VALUES(?1,?2,?3,?4,?5,?6,?7,?8)"
                          " ON CONFLICT(name) DO UPDATE SET serial=excluded.serial,"
                          "rig_alias=excluded.rig_alias,center_hz=excluded.center_hz,"
                          "tune_hz=excluded.tune_hz,mode=excluded.mode,"
                          "ppm=excluded.ppm,gain=excluded.gain",
                          -1, &stmt, NULL) != SQLITE_OK) {
      g_strlcpy(error, "SDR configuration SQL prepare failed", error_length);
      return false;
   }
   sqlite3_bind_text(stmt, 1, config->name, -1, SQLITE_TRANSIENT);
   sqlite3_bind_text(stmt, 2, config->serial, -1, SQLITE_TRANSIENT);
   sqlite3_bind_text(stmt, 3, config->rig_alias, -1, SQLITE_TRANSIENT);
   sqlite3_bind_int64(stmt, 4, config->center_hz);
   sqlite3_bind_int64(stmt, 5, config->tune_hz);
   sqlite3_bind_text(stmt, 6, config->mode, -1, SQLITE_TRANSIENT);
   sqlite3_bind_int(stmt, 7, config->ppm);
   sqlite3_bind_int(stmt, 8, config->gain_tenths);
   bool saved = sqlite3_step(stmt) == SQLITE_DONE;
   sqlite3_finalize(stmt);
   if (!saved) {
      g_strlcpy(error, "Unable to save SDR configuration", error_length);
      return false;
   }
   sdr_worker_t *w = &workers[index];
   if (index == worker_count) {
      worker_count++;
      w->fd = -1;
      w->waterfall_fd = -1;
   } else {
      stop_worker(w);
   }
   w->config = *config;
   sdr_slice_name(w->source_name, sizeof(w->source_name), config->name);
   char base[32], room[128];
   sdr_device_base(config->name, base);
   g_snprintf(room, sizeof(room), "#sdr-%08x", g_str_hash(w->source_name));
   if (!rrserver_media_sdr_waterfall_register(base, room)) {
      Log(LOG_WARN, "sdr.local", "Unable to provision RF waterfall for %s", base);
   }
   w->retry_at = 0;
   w->hardware_missing = false;
   rr_relay_catalog_dirty = true;
   if (!start_worker(w)) {
      if (!w->hardware_missing) {
         Log(LOG_WARN, "sdr.local", "Saved SDR %s; worker launch pending retry", config->name);
      }
      w->retry_at = g_get_monotonic_time() + SDR_RETRY_US;
   }
   return true;
}
typedef struct {
   const char *serial;
   bool found;
} SdrRequestDevice;
static bool request_device_match(const rrserver_sdr_device_t *device, void *user) {
   SdrRequestDevice *request = user;
   if (!strcmp(device->serial, request->serial)) {
      request->found = true;
      return true;
   }
   return false;
}
bool rrserver_sdr_local_request_slice(const char *serial, uint32_t frequency, const char *mode, char *slice, unsigned slice_size, char *error,
                                      unsigned error_length) {
   if (error && error_length) {
      *error = 0;
   }
   if (!slice || !slice_size || !serial || !valid_serial(serial) || frequency < 1000000u || frequency > UINT32_MAX - 1000000u || !mode ||
       (strcmp(mode, "AM") && strcmp(mode, "NFM"))) {
      if (error && error_length) {
         g_strlcpy(error, "Invalid SDR serial, frequency or mode", error_length);
      }
      return false;
   }
   slice[0] = 0;
   SdrRequestDevice found = {.serial = serial};
   if (!rrserver_sdr_local_devices_foreach(request_device_match, &found, error, error_length) || !found.found) {
      if (error && error_length && !*error) {
         g_strlcpy(error, "USB receiver is not present on this server", error_length);
      }
      return false;
   }
   struct rr_server_sdr_config config = {0};
   gboolean sharing = false;
   unsigned used[8] = {0};
   for (unsigned i = 0; i < worker_count; i++) {
      const struct rr_server_sdr_config *prev = &workers[i].config;
      if (!strcmp(prev->serial, serial)) {
         if (!sharing) {
            config.center_hz = prev->center_hz;
            config.ppm = prev->ppm;
            config.gain_tenths = prev->gain_tenths;
            sharing = true;
         }
      }
   }
   if (!sharing) {
      config.center_hz = frequency;
      config.ppm = 0;
      config.gain_tenths = -1;
   }
   if ((int64_t)frequency - (int64_t)config.center_hz < -1000000 || (int64_t)frequency - (int64_t)config.center_hz > 1000000) {
      if (error && error_length) {
         g_strlcpy(error, "Requested frequency outside the owner's shared center +/-1 MHz", error_length);
      }
      return false;
   }
   /* Prefer an existing sdrN hardware owner for this serial. Never
    * reconfigure an occupied slice or steal someone else's identity. */
   char base[32] = {0};
   for (unsigned i = 0; i < worker_count; i++) {
      if (strcmp(workers[i].config.serial, serial)) {
         continue;
      }
      const char *name = workers[i].config.name;
      const char *dot = strstr(name, ".slice");
      size_t n = dot ? (size_t)(dot - name) : strlen(name);
      if (n > 0 && n < sizeof(base)) {
         memcpy(base, name, n);
         base[n] = 0;
         break;
      }
   }
   if (!*base) {
      for (unsigned index = 0; index < 8; index++) {
         char candidate[32];
         g_snprintf(candidate, sizeof(candidate), "sdr%u", index);
         gboolean taken = false;
         for (unsigned i = 0; i < worker_count; i++) {
            const char *name = workers[i].config.name;
            size_t n = strlen(candidate);
            if (!strncmp(name, candidate, n) && (!name[n] || !strncmp(name + n, ".slice", 6))) {
               taken = true;
               break;
            }
         }
         if (!taken) {
            g_strlcpy(base, candidate, sizeof(base));
            break;
         }
      }
   }
   if (!*base || worker_count >= SDR_MAX) {
      if (error && error_length) {
         g_strlcpy(error, "No free SDR slice slots", error_length);
      }
      return false;
   }
   for (unsigned i = 0; i < worker_count; i++) {
      const char *name = workers[i].config.name;
      for (unsigned n = 0; n < 8; n++) {
         char proposed[64];
         g_snprintf(proposed, sizeof(proposed), "%s.slice%u", base, n);
         if (!strcmp(name, proposed) || (n == 0 && !strcmp(name, base))) {
            used[n] = 1;
         }
      }
   }
   unsigned slot = 0;
   while (slot < 8 && used[slot]) {
      slot++;
   }
   if (slot == 8) {
      if (error && error_length) {
         g_strlcpy(error, "All SDR slices are in use", error_length);
      }
      return false;
   }
   /* slice0 is represented by the bare configuration name; the media
    * endpoint still uses the canonical sdrN.slice0 identity. */
   if (slot == 0) {
      g_strlcpy(config.name, base, sizeof(config.name));
   } else {
      g_snprintf(config.name, sizeof(config.name), "%s.slice%u", base, slot);
   }
   g_strlcpy(config.serial, serial, sizeof(config.serial));
   g_strlcpy(config.mode, mode, sizeof(config.mode));
   config.tune_hz = frequency;
   if (!rrserver_sdr_local_configure(&config, error, error_length)) {
      return false;
   }
   /* Client-created receivers are process-scoped. Remove their persistent
    * row after provisioning so a hard crash cannot resurrect orphan slices. */
   sqlite3 *db = rr_server_config_db();
   sqlite3_stmt *stmt = NULL;
   bool ephemeral_ok = db && sqlite3_prepare_v2(db, "DELETE FROM server_sdr_receivers WHERE name=?1", -1, &stmt, NULL) == SQLITE_OK;
   if (ephemeral_ok) {
      sqlite3_bind_text(stmt, 1, config.name, -1, SQLITE_TRANSIENT);
      ephemeral_ok = sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(db) == 1;
   }
   sqlite3_finalize(stmt);
   if (!ephemeral_ok) {
      rrserver_sdr_local_remove(config.name);
      if (error && error_length) {
         g_strlcpy(error, "Unable to allocate transient SDR slice", error_length);
      }
      return false;
   }
   for (unsigned i = 0; i < worker_count; i++) {
      if (!strcmp(workers[i].config.name, config.name)) {
         workers[i].ephemeral = true;
         break;
      }
   }
   sdr_slice_name(slice, slice_size, config.name);
   return true;
}
bool rrserver_sdr_local_slice_state(const char *name, struct rr_server_sdr_config *out) {
   if (!initialized || !name || !out) {
      return false;
   }
   for (unsigned i = 0; i < worker_count; i++) {
      if (!strcmp(workers[i].source_name, name)) {
         *out = workers[i].config;
         return true;
      }
   }
   return false;
}
bool rrserver_sdr_local_tune(const char *name, uint32_t frequency, const char *mode, char *error, unsigned error_length) {
   if (!initialized || !name || !*name) {
      if (error && error_length) {
         g_strlcpy(error, "SDR slice is unavailable", error_length);
      }
      return false;
   }
   sdr_worker_t *w = NULL;
   for (unsigned i = 0; i < worker_count; i++) {
      if (!strcmp(workers[i].source_name, name) || !strcmp(workers[i].config.name, name)) {
         w = &workers[i];
         break;
      }
   }
   if (!w) {
      if (error && error_length) {
         g_strlcpy(error, "Unknown SDR slice", error_length);
      }
      return false;
   }
   const char *next_mode = (mode && *mode) ? mode : w->tune_queued ? w->queued_mode : w->tune_pending ? w->pending_mode : w->config.mode;
   if (strcmp(next_mode, "AM") && strcmp(next_mode, "NFM")) {
      if (error && error_length) {
         g_strlcpy(error, "Only AM and NFM are supported", error_length);
      }
      return false;
   }
   int64_t offset = (int64_t)frequency - (int64_t)w->config.center_hz;
   if (frequency < 1000000u || offset < -1000000 || offset > 1000000) {
      if (error && error_length) {
         g_snprintf(error, error_length, "Frequency outside shared RTL-SDR center +/- 1 MHz");
      }
      return false;
   }
   if (!w->tune_pending && !w->tune_queued && w->config.tune_hz == frequency && !strcmp(w->config.mode, next_mode)) {
      return true;
   }
   /* Store the requested state so a reconnect replays the most recent
    * choice. Keep the old state if a live command cannot be queued. */
   if (w->fd < 0 || !w->ready) {
      if (error && error_length) {
         g_strlcpy(error, "SDR slice is not connected; retry after READY", error_length);
      }
      return false;
   }
   /* One in-flight request per slice: seqpacket R OK has no request ID.
    * Coalesce digit-wheel changes and only commit the corresponding ACK. */
   w->queued_hz = frequency;
   g_strlcpy(w->queued_mode, next_mode, sizeof(w->queued_mode));
   w->tune_queued = true;
   (void)sdr_send_queued_tune(w);
   Log(LOG_INFO, "sdr.local", "Slice %s tuned request frequency=%u mode=%s", w->source_name, frequency, next_mode);
   return true;
}
bool rrserver_sdr_local_remove(const char *name) {
   if (!initialized || !name || !*name) {
      return false;
   }
   /* Accept both the stored bare slot-zero alias and the canonical stream
    * identity. Other slots always use their fully qualified names. */
   unsigned index = 0;
   while (index < worker_count && strcmp(workers[index].config.name, name) && strcmp(workers[index].source_name, name)) {
      index++;
   }
   if (index < worker_count && !valid_slice_name(workers[index].config.name)) {
      return false;
   }
   if (index == worker_count) {
      return false;
   }
   /* Do not kill the sole physical rrsdr process while other independent
    * slices still use its IQ stream. Deferred lease cleanup retries once
    * those dependents are gone. */
   if (workers[index].pid > 0) {
      for (unsigned i = 0; i < worker_count; i++) {
         if (i != index && !strcmp(workers[i].config.serial, workers[index].config.serial)) {
            return false;
         }
      }
   }
   if (!workers[index].ephemeral) {
      sqlite3 *db = rr_server_config_db();
      sqlite3_stmt *stmt = NULL;
      if (!db || sqlite3_prepare_v2(db, "DELETE FROM server_sdr_receivers WHERE name=?1", -1, &stmt, NULL) != SQLITE_OK) {
         sqlite3_finalize(stmt);
         return false;
      }
      sqlite3_bind_text(stmt, 1, workers[index].config.name, -1, SQLITE_TRANSIENT);
      bool removed = sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(db) == 1;
      sqlite3_finalize(stmt);
      if (!removed) {
         return false;
      }
   }
   char removed_base[32];
   sdr_device_base(workers[index].config.name, removed_base);
   char removed_room[32] = {0};
   bool had_room = rrserver_media_sdr_room(workers[index].source_name, removed_room, sizeof(removed_room));
   stop_worker(&workers[index]);
   rrserver_media_sdr_remove(workers[index].source_name);
   /* Client-allocated rooms are session-scoped. Removing the last PCM
    * source must also remove its transient room identity; otherwise the
    * directory can advertise an orphan room that rejects JOIN. */
   if (had_room && !rrserver_media_sdr_room_active(removed_room) && masterdb) {
      (void)db_room_delete(masterdb, removed_room, "server", true, false);
   }
   rr_relay_catalog_dirty = true;
   if (index + 1 < worker_count) {
      memmove(&workers[index], &workers[index + 1], (worker_count - index - 1) * sizeof(workers[0]));
   }
   worker_count--;
   memset(&workers[worker_count], 0, sizeof(workers[0]));
   bool remaining = false;
   for (unsigned i = 0; i < worker_count; i++) {
      char base[32];
      sdr_device_base(workers[i].config.name, base);
      if (!strcmp(base, removed_base)) {
         remaining = true;
         break;
      }
   }
   if (!remaining) {
      rrserver_media_sdr_waterfall_remove(removed_base);
   }
   return true;
}
void rrserver_sdr_local_foreach(rrserver_sdr_visit_fn visit, void *user) {
   if (!visit) {
      return;
   }
   for (unsigned i = 0; i < worker_count; i++) {
      sdr_worker_t *w = &workers[i];
      if (visit(&w->config, w->pid > 0 || sdr_owner(w) != NULL, w->tuned, user)) {
         break;
      }
   }
}
void rrserver_sdr_local_fini(void) {
   g_clear_pointer(&sdr_devices, g_ptr_array_unref);
   g_clear_pointer(&sdr_inventory_path, g_free);
   sdr_inventory_deadline = 0;
   sdr_inventory_error[0] = 0;
   if (!initialized) {
      return;
   }
   for (unsigned i = 0; i < worker_count; i++) {
      char base[32];
      sdr_device_base(workers[i].config.name, base);
      stop_worker(&workers[i]);
      rrserver_media_sdr_remove(workers[i].source_name);
      rrserver_media_sdr_waterfall_remove(base);
   }
   worker_count = 0;
   initialized = false;
   if (socket_dir) {
      rmdir(socket_dir);
      g_clear_pointer(&socket_dir, g_free);
   }
}
