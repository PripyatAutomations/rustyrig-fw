// rrserver/serial.c: Support for serial ports, real and pty emulated
//
//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
// Authenticated, exclusive serial-device exports over MODEM/seri frames.
#include <librrprotocol/transport.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <libfwdspmgr/dsp-worker.h>
#include <sys/stat.h>
#include <time.h>
#include <glib.h>
#include <librustyaxe/core.h>
#include <librustyaxe/io.serial.h>
#include <librrprotocol/rrprotocol.h>
#include <librrprotocol/ws.serial.h>
#include <librrprotocol/objects.h>
#include <rrserver/serial.h>
#include <rrserver/modem.rate.h>
#include "audio.routing.h"
#include <rrserver/connection.state.h>
#include <rrserver/discovery.h>
#include <rrserver/gps.h>
#include <rrserver/rig.registry.h>
#include <rrserver/globalstate.h>
extern struct GlobalState rig;

#define SERIAL_PORTS_MAX 32
#define SERIAL_STREAMS_MAX 256

// Stream zero is reserved. Allocate each of the 255 wire IDs at most once
// per connection: acknowledged packets can still be replayed after close.
struct serial_session {
   rrconn_t *client;
   uint8_t live[SERIAL_STREAMS_MAX]; // IDs issued during this connection
   struct serial_session *next;
};

struct serial_export {
   char name[64], path[PATH_MAX], client_name[64], slave[128], gps_scope[64];
   unsigned service; // 0 raw export, 1 GPS input, 2 GPS output
   bool pty, dropping, nmea_output, autodiscovered, virtual_modem;
   rr_dsp_worker_t worker;
   gint64 modem_retry_at;
   unsigned modem_failures;
   char command[PATH_MAX];
   char modem_rig[64];
   FILE *traffic_log;
   unsigned long pcm_dropped;
   bool tx_pcm_carry_valid;
   uint8_t tx_pcm_carry;
   int keeper;
   unsigned char *buffer;
   size_t buffer_limit, buffered;
   char line[512];
   size_t line_len;
   char decode_line[2048];
   size_t decode_len;
   bool decode_dropping;
   uint32_t decode_seq;
   rrconn_t *decode_subscribers[16];
   rr_serial_settings_t settings, defaults;
   struct termios original;
   rrconn_t *owner;
   int fd;
   uint8_t stream;
   uint32_t tx_seq, rx_seq;
   bool rx_pending, close_pending;
   unsigned char pending[RR_SERIAL_BLOCK_MAX];
   size_t pending_len, pending_offset;
};

static struct serial_export exports[SERIAL_PORTS_MAX];
static unsigned count;
static rrserver_modem_pcm_output_fn modem_pcm_output;
static void *modem_pcm_output_user;
void rrserver_serial_modem_pcm_set_output(rrserver_modem_pcm_output_fn callback, void *userdata) {
   modem_pcm_output = callback;
   modem_pcm_output_user = callback ? userdata : NULL;
}

/* A persistent decoder is a real RX consumer. Keep bridge hardware awake only while a local bound worker is alive; no terminal must be connected. */
bool rrserver_serial_rx_demand(const struct rr_server_rig *radio) {
   if (!radio || !rig.rigs) {
      return false;
   }
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);

   if (!alias) {
      return false;
   }

   for (unsigned i = 0; i < count; i++) {
      if (exports[i].virtual_modem && exports[i].fd >= 0 && !strcmp(exports[i].modem_rig, alias)) {
         return true;
      }
   }

   return false;
}

void rrserver_serial_modem_pcm_foreach(rrserver_modem_pcm_visitor_t visit, void *userdata) {
   if (!visit) {
      return;
   }
   for (unsigned i = 0; i < count; i++) {
      const struct serial_export *p = &exports[i];
      if (!p->virtual_modem) {
         continue;
      }
      if (visit(p->name, p->modem_rig, p->fd >= 0, p->worker.tx_pcm_fd >= 0, userdata)) {
         break;
      }
   }
}
/* A native-rate modem source must be real physical capture: never
 * fabricate 44.1/48 kHz samples from the 16 kHz legacy bus.
 * The last worker argument explicitly declares the FD4 capture clock. */
static unsigned modem_native_hq_rate(const struct serial_export *p) {
   return p && p->virtual_modem ? rr_modem_hq_rate_from_command(p->command) : 0;
}
bool rrserver_serial_modem_is_aprs(const char *name) {
   if (!name || !*name) {
      return false;
   }
   for (unsigned i = 0; i < count; i++) {
      if (!strcmp(exports[i].name, name) && exports[i].virtual_modem) {
         return strstr(exports[i].command, "rrmodem-aprs") != NULL;
      }
   }
   return false;
}
unsigned rrserver_serial_modem_hq_rate(const char *name) {
   if (!name || !*name) {
      return 0;
   }
   for (unsigned i = 0; i < count; i++) {
      if (!strcmp(exports[i].name, name)) {
         return modem_native_hq_rate(&exports[i]);
      }
   }
   return 0;
}
/* The PCM endpoint is a named worker, not a serial tunnel. It has the
 * same typed input behavior as any other 16k PCM graph consumer. */
bool rrserver_serial_modem_pcm_input(const char *name, const void *samples, size_t len) {
   if (!name || !*name || !samples || !len || (len & 1u)) {
      return false;
   }
   for (unsigned i = 0; i < count; i++) {
      struct serial_export *p = &exports[i];
      if (!p->virtual_modem || strcmp(p->name, name)) {
         continue;
      }
      if (modem_native_hq_rate(p)) {
         return false;
      }
      if (p->fd < 0 || p->worker.rx_pcm_fd < 0) {
         return false;
      }
      ssize_t n = write(p->worker.rx_pcm_fd, samples, len);
      if (n != (ssize_t)len) {
         p->pcm_dropped++;
         return false;
      }
      return true;
   }
   return false;
}
/* RX fanout is nonblocking: no worker can hold up the capture callback. */
void rrserver_serial_rx_pcm(struct rr_server_rig *radio, const void *samples, size_t len) {
   if (!radio || !samples || !len || !rig.rigs) {
      return;
   }
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);

   if (!alias) {
      return;
   }

   for (unsigned i = 0; i < count; i++) {
      struct serial_export *p = &exports[i];

      if (!p->virtual_modem || strcmp(p->modem_rig, alias)) {
         continue;
      }
      /* Legacy all-modems graph branch; new graph consumers address the
       * same PCM adapter by their own endpoint names. */
      rrserver_serial_modem_pcm_input(p->name, samples, len);
   }
}

/* Native capture → explicitly wired high-rate modem workers only. No 16k bus is mixed into
 * the high-rate modem or grants permission to transmit. A worker's
 * declared sample rate must agree with the capture's actual clock. */
void rrserver_serial_rx_pcm_hq(struct rr_server_rig *radio, const void *samples, size_t len, unsigned sample_rate_hz) {
   if (!radio || !samples || !len || (len & 1u) || !rig.rigs || (sample_rate_hz != 44100 && sample_rate_hz != 48000)) {
      return;
   }
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   const char *rig_id = rr_server_rig_id(radio);
   if (!alias || !rig_id) {
      return;
   }
   for (unsigned i = 0; i < count; i++) {
      struct serial_export *p = &exports[i];
      if (strcmp(p->modem_rig, alias) || modem_native_hq_rate(p) != sample_rate_hz || !rrserver_audio_routing_modem_hq_input(rig_id, p->name) || p->fd < 0 ||
          p->worker.rx_pcm_fd < 0) {
         continue;
      }
      ssize_t n = write(p->worker.rx_pcm_fd, samples, len);
      if (n != (ssize_t)len) {
         p->pcm_dropped++;
      }
   }
}
/* Reversible hex lines retain NULs and arbitrary modem payloads. */
static void modem_log(struct serial_export *p, const char *direction, const void *bytes, size_t length) {
   if (!p->traffic_log || !bytes || !length) {
      return;
   }
   const unsigned char *data = bytes;
   char *session_id = p->owner ? g_compute_checksum_for_string(G_CHECKSUM_SHA256, p->owner->token, -1) : NULL;

   if (session_id) {
      session_id[20] = '\0';
   }
   fprintf(p->traffic_log, "%lld\t%s\t%s\t%s\t", (long long)time(NULL), p->owner ? p->owner->chatname : "-", session_id ? session_id : "-", direction);
   g_free(session_id);

   for (size_t j = 0; j < length; j++) {
      fprintf(p->traffic_log, "%02x", data[j]);
   }

   fputc('\n', p->traffic_log);
}

/* Stable, bounded copy for privileged session reporting. Never expose FDs. */
void rrserver_serial_client_exports(const struct rrconn *client, char *out, size_t size) {
   if (!out || !size) {
      return;
   }
   out[0] = 0;

   if (!client) {
      return;
   }

   for (unsigned i = 0; i < count; i++) {
      if (exports[i].owner != client) {
         continue;
      }
      size_t used = strlen(out);

      if (used >= size - 1) {
         break;
      }
      snprintf(out + used, size - used, "%s%s", used ? ", " : "", exports[i].name);
   }
}

static struct serial_session *sessions;
/* Auto-export present USB serial devices by default; exports remain subject to the existing per-user serial / serial.<name> authorization checks. */
static bool serial_auto_name(const char *name) {
   const char *suffix = NULL;

   if (g_str_has_prefix(name, "ttyUSB")) {
      suffix = name + 6;
   } else if (g_str_has_prefix(name, "ttyACM")) {
      suffix = name + 6;
   }

   if (!suffix || !*suffix) {
      return false;
   }

   for (const char *p = suffix; *p; p++) {
      if (!g_ascii_isdigit(*p)) {
         return false;
      }
   }

   return true;
}

static void serial_discover_usb(void) {
   if (!cfg_get_bool("serial.auto-export-usb", true)) {
      return;
   }

   /* Remove disconnected auto-exports only when they aren't owned. Keep an owned device's state intact until its session is closed. */
   for (unsigned i = 0; i < count;) {
      struct serial_export *p = &exports[i];
      struct stat st;

      if (p->autodiscovered && !p->owner && (stat(p->path, &st) || !S_ISCHR(st.st_mode))) {
         exports[i] = exports[--count];
         memset(&exports[count], 0, sizeof(exports[count]));
      } else {
         i++;
      }
   }

   GDir *dir = g_dir_open("/dev", 0, NULL);

   if (!dir) {
      return;
   }
   const char *name;
   while (count < SERIAL_PORTS_MAX && (name = g_dir_read_name(dir))) {
      if (!serial_auto_name(name)) {
         continue;
      }
      bool exists = false;

      for (unsigned i = 0; i < count; i++) {
         if (!strcmp(exports[i].name, name)) {
            exists = true;
            break;
         }
      }

      if (exists) {
         continue;
      }
      char path[PATH_MAX];
      snprintf(path, sizeof(path), "/dev/%s", name);
      struct stat st;

      if (stat(path, &st) || !S_ISCHR(st.st_mode)) {
         continue;
      }
      struct serial_export *p = &exports[count++];
      memset(p, 0, sizeof(*p));
      snprintf(p->name, sizeof(p->name), "%s", name);
      snprintf(p->path, sizeof(p->path), "%s", path);
      p->fd = p->keeper = -1;
      p->autodiscovered = true;
      p->buffer_limit = 16384;
      p->settings = (rr_serial_settings_t){.baud = 9600, .bits = 8, .parity = 'n', .stops = 1};
      p->defaults = p->settings;
   }
   g_dir_close(dir);
}

static rr_event_token_t request_token, modem_request_token, closed_token, frame_token, gps_token, nmea_token, inventory_token, catalog_token;

static bool allowed(rrconn_t *client, const struct serial_export *port) {
   if (!client || !client->authenticated || !client->user || client->user->password_change_required ||
       (client->user->password_expires > 0 && client->user->password_expires <= now) || !cfg_get_bool("serial.enable", true)) {
      return false;
   }

   if (!port) {
      return false;
   }
   char privilege[sizeof(port->name) + 7];
   snprintf(privilege, sizeof(privilege), "serial.%s", port->name);

   return has_priv(client->user->uid, "serial") || has_priv(client->user->uid, privilege);
}

static void reply(rrconn_t *client, const char *cmd, const char *name, const struct serial_export *port, const char *error) {
   dict *d = dict_new();

   if (!d) {
      return;
   }
   dict_add(d, "msg.type", "serial");
   dict_add(d, "serial.cmd", cmd);

   if (name) {
      dict_add(d, "serial.name", name);
   }

   if (error) {
      dict_add(d, "serial.error", error);
   }

   if (port) {
      char mode[4];
      rr_serial_mode_format(&port->settings, mode);
      dict_add(d, "serial.port", port->name);
      dict_add(d, "serial.kind", port->virtual_modem ? "modem" : "physical");
      dict_add_int(d, "serial.stream", port->stream);
      dict_add_uint(d, "serial.baud", port->settings.baud);
      dict_add(d, "serial.mode", mode);
      dict_add_uint(d, "serial.seq", !strcmp(cmd, "written") ? port->tx_seq : port->rx_seq);
   }
   ws_send_dict(NULL, client, d, WEBSOCKET_OP_TEXT);
   dict_free(d);
}

/* A software modem exposes a full-duplex byte stream over stdin/stdout. Its separate RF/audio/PTT control plane is managed by the modem worker. */
static int open_modem_worker(struct serial_export *p) {
   rr_dsp_worker_init(&p->worker);

   if (!rr_dsp_worker_spawn(&p->worker, p->command)) {
      return -1;
   }

   /* Serial data is routed through the existing MODEM binary transport. PCM/control descriptors are reserved for the rig-bound supervisor. */
   return p->worker.serial_fd;
}

/* A modem belongs to its rig, not to an attached WebSocket. Detaching a client leaves the subprocess alive and able to monitor RF. */
static void modem_failed(struct serial_export *p) {
   if (!p->virtual_modem) {
      return;
   }
   p->tx_pcm_carry_valid = false;
   p->decode_len = 0;
   p->decode_dropping = false;
   rr_dsp_worker_stop(&p->worker);
   p->fd = -1;
   unsigned delay = 1u << (p->modem_failures < 5 ? p->modem_failures : 5);

   if (p->modem_failures < 5) {
      p->modem_failures++;
   }
   p->modem_retry_at = g_get_monotonic_time() + (gint64)delay * G_USEC_PER_SEC;
   Log(LOG_WARN, "serial.modem", "%s worker unavailable; retry in %u s", p->name, delay);
}

static void modem_ensure_running(struct serial_export *p) {
   if (!p->virtual_modem || p->fd >= 0 || g_get_monotonic_time() < p->modem_retry_at) {
      return;
   }
   p->fd = open_modem_worker(p);

   if (p->fd >= 0) {
      p->tx_pcm_carry_valid = false;
      p->modem_retry_at = 0;
      p->modem_failures = 0;
      Log(LOG_INFO, "serial.modem", "%s worker started", p->name);
   } else {
      modem_failed(p);
   }
}

static void close_port(struct serial_export *p) {
   if (p->virtual_modem) {
      /* Persistent worker: clear only the client's stream state. */
   } else if (p->pty) {
      rr_serial_pty_close(p->fd, p->keeper, p->path, p->slave);
   } else {
      rr_serial_device_close(p->fd, &p->original);
   }
   p->keeper = -1;
   free(p->buffer);
   p->buffer = NULL;
   p->buffered = 0;

   if (!p->virtual_modem) {
      p->fd = -1;
   }
   p->owner = NULL;
   p->stream = 0;
   p->client_name[0] = '\0';
   p->pending_len = p->pending_offset = 0;
   p->rx_pending = false;
   p->close_pending = false;
   p->settings = p->defaults;
}

static struct serial_export *owned(rrconn_t *client, const char *name) {
   for (unsigned i = 0; i < count; i++) {
      if (exports[i].owner == client && name && !strcmp(exports[i].client_name, name)) {
         return &exports[i];
      }
   }

   return NULL;
}

static bool settings_from(dict *d, rr_serial_settings_t *settings) {
   rr_serial_settings_t proposed = *settings;
   const char *mode = dict_get(d, "serial.mode", NULL);

   if (mode && !rr_serial_mode_parse(mode, &proposed)) {
      return false;
   }

   val_type_t type = dict_get_type(d, "serial.baud");

   if (type != VAL_END) {
      long value;

      if (type == VAL_STR) {
         const char *text = dict_get(d, "serial.baud", "");
         char *end = NULL;
         errno = 0;
         value = strtol(text, &end, 10);

         if (errno || !*text || *end) {
            return false;
         }
      } else {
         if (type != VAL_INT && type != VAL_UINT && type != VAL_LONG && type != VAL_ULONG && type != VAL_LLONG && type != VAL_ULLONG) {
            return false;
         }
         dict_value_t checked;

         if (!rr_object_value_get(d, "serial.baud", VAL_LONG, &checked)) {
            return false;
         }
         value = checked.l;
      }

      if (value < 0 || value > 921600) {
         return false;
      }
      proposed.baud = value;
   }
   *settings = proposed;

   return true;
}

static unsigned allocate_stream(rrconn_t *client) {
   struct serial_session *s = sessions;
   while (s && s->client != client) {
      s = s->next;
   }

   if (!s) {
      s = calloc(1, sizeof(*s));

      if (!s) {
         return 0;
      }
      s->client = client;
      s->next = sessions;
      sessions = s;
   }

   // Do not recycle a stream until its connection ends.
   for (unsigned candidate = 1; candidate < SERIAL_STREAMS_MAX; candidate++) {
      if (!s->live[candidate]) {
         s->live[candidate] = 1;

         return candidate;
      }
   }

   return 0;
}

static void request(const char *event, const char *data, rrconn_t *client, void *user) {
   dict *d = json2dict(data);

   if (!d) {
      return;
   }
   const char *cmd = dict_get(d, "serial.cmd", "");
   const char *name = dict_get(d, "serial.name", "");
   dict_value_t number;

   if ((dict_get_type(d, "serial.stream") != VAL_END && (!rr_object_value_get(d, "serial.stream", VAL_UINT, &number) || number.ui >= SERIAL_STREAMS_MAX)) ||
       (dict_get_type(d, "serial.seq") != VAL_END && !rr_object_value_get(d, "serial.seq", VAL_UINT, &number))) {
      reply(client, "error", name, NULL, "invalid-request");
      goto done;
   }

   if (!strcmp(cmd, "list") || !strcmp(cmd, "open")) {
      serial_discover_usb();
   }
   struct serial_export *p = owned(client, name);

   if (!strcmp(cmd, "list")) {
      for (unsigned i = 0; i < count; i++) {
         if (!exports[i].service && allowed(client, &exports[i])) {
            reply(client, "available", exports[i].name, &exports[i], NULL);
         }
      }

      reply(client, "list-end", NULL, NULL, NULL);
      goto done;
   }

   if (!strcmp(cmd, "open")) {
      const char *port = dict_get(d, "serial.port", NULL);

      if (!*name || strlen(name) >= 64 || (dict_get_type(d, "serial.path") != VAL_END || !port || !*port || strchr(port, '/'))) {
         reply(client, "error", name, NULL, "invalid-request");
         goto done;
      }

      if (p) {
         if (!allowed(client, p) || strcmp(p->name, port)) {
            reply(client, "error", name, NULL, "forbidden-device");
         } else {
            reply(client, "opened", name, p, NULL);
         }
         goto done;
      }

      for (unsigned i = 0; i < count; i++) {
         if (!exports[i].service && (port && !strcmp(exports[i].name, port))) {
            p = &exports[i];
            break;
         }
      }

      if (!p) {
         reply(client, "error", name, NULL, "not-found");
         goto done;
      }

      if (!allowed(client, p)) {
         reply(client, "error", name, NULL, "forbidden-device");
         goto done;
      }

      if (p->owner) {
         reply(client, "error", name, NULL, "device-busy");
         goto done;
      }
      struct stat candidate, existing;

      if (!p->virtual_modem && !stat(p->path, &candidate)) {
         for (unsigned i = 0; i < count; i++) {
            if (exports[i].owner && !fstat(exports[i].fd, &existing) && candidate.st_rdev == existing.st_rdev) {
               reply(client, "error", name, NULL, "device-busy");
               goto done;
            }
         }
      }
      rr_serial_settings_t proposed = p->settings;

      if (!settings_from(d, &proposed)) {
         reply(client, "error", name, NULL, "invalid-settings");
         goto done;
      }
      p->buffer = malloc(p->buffer_limit);

      if (!p->buffer) {
         reply(client, "error", name, NULL, "no-buffer-memory");
         goto done;
      }

      if (p->virtual_modem) {
         modem_ensure_running(p);
      } else {
         p->fd = rr_serial_device_open(p->path, &proposed, &p->original);
      }

      if (p->fd < 0) {
         free(p->buffer);
         p->buffer = NULL;
         reply(client, "error", name, NULL, "device-open-failed");
         goto done;
      }
      unsigned stream = allocate_stream(client);

      if (!stream) {
         close_port(p);
         reply(client, "error", name, NULL, "stream-limit-reconnect");
         goto done;
      }
      p->settings = proposed;
      p->owner = client;
      p->stream = stream;
      p->tx_seq = p->rx_seq = 0;
      snprintf(p->client_name, sizeof(p->client_name), "%s", name);
      reply(client, "opened", name, p, NULL);
      goto done;
   }

   if (!p || !allowed(client, p)) {
      reply(client, "error", name, NULL, "not-open");
      goto done;
   }
   unsigned stream = dict_get_uint(d, "serial.stream", 0);

   if (stream && stream != p->stream) {
      goto done;
   }

   if (!strcmp(cmd, "close")) {
      // Complete queued writes before closing; the ID remains consumed.
      if (!p->pending_len) {
         reply(client, "closed", name, p, NULL);
         close_port(p);
      } else {
         p->close_pending = true; // close after the in-flight block is written
      }
   } else if (!strcmp(cmd, "configure")) {
      if (p->virtual_modem) {
         reply(client, "error", name, p, "unsupported-settings");
         goto done;
      }
      rr_serial_settings_t proposed = p->settings;

      if (!settings_from(d, &proposed) || !rr_serial_settings_apply(p->fd, &proposed)) {
         reply(client, "error", name, p, "settings-failed");
      } else {
         p->settings = proposed;
         reply(client, "configured", name, p, NULL);
      }
   } else if (!strcmp(cmd, "read")) {
      if (p->rx_pending && dict_get_uint(d, "serial.seq", 0) == p->rx_seq) {
         p->rx_pending = false;
      }
   } else {
      reply(client, "error", name, p, "unknown-command");
   }
done:
   dict_free(d);
}

static void frame(const char *event, const void *data, size_t len, rrconn_t *client, void *user) {
   struct rr_binframe f;

   if (rr_binframe_parse(data, len, &f) ||
       !(f.hdr.subsystem == RR_BINFRAME_SUBSYS_MODEM && !memcmp(f.hdr.codec, RR_SERIAL_FRAME_CODEC, 4) && f.hdr.vfo == RR_BINFRAME_VFO_NA &&
         f.hdr.rig == RR_BINFRAME_RIG_NA && f.hdr.stream && f.len && f.len <= RR_SERIAL_BLOCK_MAX &&
         (f.hdr.direction == RR_BINFRAME_DIR_TX || f.hdr.direction == RR_BINFRAME_DIR_RX)) ||
       f.hdr.direction != RR_BINFRAME_DIR_TX || len != RR_BINFRAME_HDR_LEN + f.len) {
      return;
   }

   for (unsigned i = 0; i < count; i++) {
      struct serial_export *p = &exports[i];

      if (p->service || p->owner != client || p->stream != f.hdr.stream || !allowed(client, p)) {
         continue;
      }

      if (p->pending_len || f.hdr.seq != p->tx_seq + 1) {
         reply(client, "error", p->client_name, p, "invalid-sequence");
         close_port(p);

         return;
      }
      memcpy(p->pending, f.data, f.len);
      p->pending_len = f.len;
      p->pending_offset = 0;
      p->tx_seq = f.hdr.seq;

      return;
   }
}

/* Decoder subscriptions are RX-only; they do not claim the exclusive serial
 * port and cannot grant TX/PTT. They reuse the serial export's ACL. */
static void modem_reply(rrconn_t *client, const char *cmd, const struct serial_export *p, const char *error) {
   dict *d = dict_new();
   if (!d) {
      return;
   }
   dict_add(d, "msg.type", "modem");
   dict_add(d, "modem.cmd", cmd);
   if (p) {
      dict_add(d, "modem.port", p->name);
      dict_add(d, "modem.rig", p->modem_rig);
      dict_add(d, "modem.engine",
               strstr(p->command, "rrmodem-aprs")                                       ? "aprs"
               : strstr(p->command, "rrmodem-wefax")                                    ? "wefax"
               : strstr(p->command, "rrmodem-hell")                                     ? "hell"
               : strstr(p->command, "rrmodem-mfsk")                                     ? "mfsk"
               : strstr(p->command, "rrmodem-navtex") && strstr(p->command, " AMTOR-B") ? "amtor"
               : strstr(p->command, "rrmodem-navtex")                                   ? "navtex"
               : strstr(p->command, "rrmodem-contestia")                                ? "contestia"
               : strstr(p->command, "rrmodem-domino")                                   ? "domino"
               : strstr(p->command, "rrmodem-sstv")                                     ? "sstv"
               : strstr(p->command, "rrmodem-rtty")                                     ? "rtty"
               : strstr(p->command, "rrmodem-multimon")                                 ? "multimon"
               : strstr(p->command, "rrmodem-ft8")                                      ? "ft8"
               : strstr(p->command, "rrmodem-ft4")                                      ? "ft4"
               : strstr(p->command, "rrmodem-wspr")                                     ? "wspr"
               : strstr(p->command, "rrmodem-psk")                                      ? "psk"
               : strstr(p->command, "rrmodem-olivia")                                   ? "olivia"
                                                                                        : "unknown");
   }
   if (error) {
      dict_add(d, "modem.error", error);
   }
   ws_send_dict(NULL, client, d, WEBSOCKET_OP_TEXT);
   dict_free(d);
}

static void modem_request(const char *event, const char *payload, rrconn_t *client, void *user) {
   (void)event;
   (void)user;
   if (!client || !client->authenticated || !payload) {
      return;
   }
   dict *d = json2dict(payload);
   if (!d) {
      return;
   }
   const char *cmd = dict_get(d, "modem.cmd", "");
   const char *port = dict_get(d, "modem.port", "");
   if (!strcmp(cmd, "list")) {
      for (unsigned i = 0; i < count; i++) {
         struct serial_export *p = &exports[i];
         if (p->virtual_modem && allowed(client, p)) {
            modem_reply(client, "available", p, NULL);
         }
      }
      modem_reply(client, "list-end", NULL, NULL);
   } else if (!strcmp(cmd, "subscribe") || !strcmp(cmd, "unsubscribe")) {
      struct serial_export *p = NULL;
      for (unsigned i = 0; i < count; i++) {
         if (exports[i].virtual_modem && !strcmp(exports[i].name, port)) {
            p = &exports[i];
            break;
         }
      }
      if (!p || !allowed(client, p)) {
         modem_reply(client, "error", NULL, "forbidden-or-unknown");
      } else {
         unsigned free_slot = 16;
         bool found = false;
         for (unsigned i = 0; i < 16; i++) {
            if (p->decode_subscribers[i] == client) {
               found = true;
            }
            if (!p->decode_subscribers[i] && free_slot == 16) {
               free_slot = i;
            }
         }
         if (!strcmp(cmd, "unsubscribe")) {
            for (unsigned i = 0; i < 16; i++) {
               if (p->decode_subscribers[i] == client) {
                  p->decode_subscribers[i] = NULL;
               }
            }
            modem_reply(client, "unsubscribed", p, NULL);
         } else if (found || free_slot < 16) {
            if (!found) {
               p->decode_subscribers[free_slot] = client;
            }
            modem_reply(client, "subscribed", p, NULL);
         } else {
            modem_reply(client, "error", p, "subscriber-limit");
         }
      }
   } else {
      modem_reply(client, "error", NULL, "invalid-command");
   }
   dict_free(d);
}

static void modem_publish_line(struct serial_export *p) {
   p->decode_line[p->decode_len] = 0;
   /* SSTV's local filename must not be sent as a remote image reference. */
   if (g_str_has_prefix(p->decode_line, "SSTV_IMAGE ")) {
      return;
   }
   uint32_t seq = ++p->decode_seq;
   for (unsigned i = 0; i < 16; i++) {
      rrconn_t *client = p->decode_subscribers[i];
      if (!client) {
         continue;
      }
      if (!allowed(client, p)) {
         p->decode_subscribers[i] = NULL;
         continue;
      }
      if (!client->native_transport || rr_transport_queued_bytes(client->native_transport) > 2097152) {
         continue;
      }
      dict *d = dict_new();
      if (!d) {
         continue;
      }
      dict_add(d, "msg.type", "modem");
      dict_add(d, "modem.cmd", "event");
      dict_add(d, "modem.port", p->name);
      dict_add(d, "modem.rig", p->modem_rig);
      dict_add(d, "modem.engine",
               strstr(p->command, "rrmodem-aprs")                                       ? "aprs"
               : strstr(p->command, "rrmodem-wefax")                                    ? "wefax"
               : strstr(p->command, "rrmodem-hell")                                     ? "hell"
               : strstr(p->command, "rrmodem-mfsk")                                     ? "mfsk"
               : strstr(p->command, "rrmodem-navtex") && strstr(p->command, " AMTOR-B") ? "amtor"
               : strstr(p->command, "rrmodem-navtex")                                   ? "navtex"
               : strstr(p->command, "rrmodem-contestia")                                ? "contestia"
               : strstr(p->command, "rrmodem-domino")                                   ? "domino"
               : strstr(p->command, "rrmodem-sstv")                                     ? "sstv"
               : strstr(p->command, "rrmodem-rtty")                                     ? "rtty"
               : strstr(p->command, "rrmodem-multimon")                                 ? "multimon"
               : strstr(p->command, "rrmodem-ft8")                                      ? "ft8"
               : strstr(p->command, "rrmodem-ft4")                                      ? "ft4"
               : strstr(p->command, "rrmodem-wspr")                                     ? "wspr"
               : strstr(p->command, "rrmodem-psk")                                      ? "psk"
               : strstr(p->command, "rrmodem-olivia")                                   ? "olivia"
                                                                                        : "unknown");
      dict_add(d, "modem.line", p->decode_line);
      dict_add_uint(d, "modem.seq", seq);
      ws_send_dict(NULL, client, d, WEBSOCKET_OP_TEXT);
      dict_free(d);
   }
}
static void modem_decode_bytes(struct serial_export *p, const unsigned char *bytes, size_t n) {
   for (size_t j = 0; j < n; j++) {
      unsigned char ch = bytes[j];
      if (ch == '\n') {
         if (!p->decode_dropping && p->decode_len) {
            modem_publish_line(p);
         }
         p->decode_len = 0;
         p->decode_dropping = false;
      } else if (ch == '\r') {
         continue;
      } else if ((ch < 32 && ch != '\t') || p->decode_len + 1 >= sizeof(p->decode_line)) {
         p->decode_len = 0;
         p->decode_dropping = true;
      } else if (!p->decode_dropping) {
         p->decode_line[p->decode_len++] = (char)ch;
      }
   }
}

static void closed(const char *event, const char *data, rrconn_t *client, void *user) {
   if (!client) {
      return;
   }

   for (unsigned i = 0; i < count; i++) {
      if (exports[i].owner == client) {
         close_port(&exports[i]);
      }
      for (unsigned j = 0; j < 16; j++) {
         if (exports[i].decode_subscribers[j] == client) {
            exports[i].decode_subscribers[j] = NULL;
         }
      }
   }

   struct serial_session **link = &sessions;
   while (*link && (*link)->client != client) {
      link = &(*link)->next;
   }

   if (*link) {
      struct serial_session *s = *link;
      *link = s->next;
      free(s);
   }
}

static void gps_output(const char *event, const char *data, rrconn_t *client, void *user) {
   dict *d = data && data[0] == '{' ? json2dict(data) : NULL;

   if (!d) {
      return;
   }
   const char *scope = dict_get(d, "gps.source", "station");
   int32_t lat = (int32_t)dict_get_long(d, "gps.lat", 0);
   int32_t lon = (int32_t)dict_get_long(d, "gps.lon", 0);
   uint8_t flags = (uint8_t)dict_get_int(d, "gps.flags", 0);
   char sentence[512];
   bool raw = !strcmp(event, "serial.gps.nmea");
   const char *input = dict_get(d, "gps.nmea", "");
   size_t n = raw ? strlen(input) : rr_nmea_rmc(lat, lon, flags, time(NULL), sentence, sizeof(sentence));

   if (raw) {
      if (n >= sizeof(sentence)) {
         dict_free(d);

         return;
      }
      memcpy(sentence, input, n + 1);
   }

   if (n && rr_nmea_valid(sentence)) {
      for (unsigned i = 0; i < count; i++) {
         struct serial_export *p = &exports[i];

         if (p->service != 2 || p->fd < 0 || strcmp(rrserver_gps_public_scope(p->gps_scope), scope)) {
            continue;
         }

         if (raw ? !p->nmea_output : (p->nmea_output && !dict_get_bool(d, "gps.fixed", false))) {
            continue;
         }

         if (n + 2 > p->buffer_limit - p->buffered) {
            Log(LOG_WARN, "serial", "%s GPS output buffer full", p->name);
            continue;
         }
         memcpy(p->buffer + p->buffered, sentence, n);
         p->buffered += n;
         p->buffer[p->buffered++] = '\r';
         p->buffer[p->buffered++] = '\n';
      }
   }
   dict_free(d);
}

static void gps_input(struct serial_export *p, const char *data, size_t len) {
   for (size_t i = 0; i < len; i++) {
      char ch = data[i];

      if (ch == '\r' || ch == '\n') {
         if (!p->dropping && p->line_len) {
            p->line[p->line_len] = '\0';

            if (rr_nmea_valid(p->line)) {
               dict *d = dict_new();

               if (d) {
                  dict_add(d, "gps.source", p->gps_scope);
                  dict_add(d, "gps.nmea", p->line);
                  event_emit_dict("serial.gps.input", NULL, d);
                  dict_free(d);
               }
            }
         }
         p->line_len = 0;
         p->dropping = false;
      } else if ((unsigned char)ch < 32 || (unsigned char)ch > 126) {
         p->dropping = true;
         p->line_len = 0;
      } else if (!p->dropping) {
         if (p->line_len + 1 >= sizeof(p->line)) {
            p->dropping = true;
            p->line_len = 0;
         } else {
            p->line[p->line_len++] = ch;
         }
      }
   }
}

/* Modem PCM output (fd5) is ordinary graph-source audio, not a serial
 * message and not an implicit transmitter input. Drain even without a
 * consumer, so a future connection cannot replay old waveforms. SOCK_STREAM
 * may split a 16-bit sample across reads; preserve byte alignment. */
static void modem_pcm_drain(struct serial_export *p) {
   if (!p || !p->virtual_modem || p->fd < 0 || p->worker.tx_pcm_fd < 0) {
      return;
   }
   for (unsigned i = 0; i < 16; i++) {
      uint8_t raw[2048];
      ssize_t n = recv(p->worker.tx_pcm_fd, raw, sizeof(raw), MSG_DONTWAIT);
      if (n <= 0) {
         bool retry = n < 0 && (errno == EAGAIN || errno == EINTR);
#if EWOULDBLOCK != EAGAIN
         if (n < 0 && errno == EWOULDBLOCK) {
            retry = true;
         }
#endif
         if (!retry) {
            close(p->worker.tx_pcm_fd);
            p->worker.tx_pcm_fd = -1;
            p->tx_pcm_carry_valid = false;
         }
         break;
      }
      uint8_t pcm[2050];
      size_t used = 0;
      if (p->tx_pcm_carry_valid) {
         pcm[used++] = p->tx_pcm_carry;
         p->tx_pcm_carry_valid = false;
      }
      memcpy(pcm + used, raw, (size_t)n);
      used += (size_t)n;
      if (used & 1u) {
         p->tx_pcm_carry = pcm[--used];
         p->tx_pcm_carry_valid = true;
      }
      if (used && modem_pcm_output) {
         modem_pcm_output(p->name, p->modem_rig, pcm, used, modem_pcm_output_user);
      }
   }
}
bool rrserver_serial_poll(void) {
   bool active = false;

   for (unsigned i = 0; i < count; i++) {
      struct serial_export *p = &exports[i];

      if (p->service) {
         if (p->fd < 0) {
            continue;
         }
         active = true;

         if (p->service == 2 && p->buffered) {
            ssize_t n = write(p->fd, p->buffer, p->buffered);

            if (n > 0) {
               p->buffered -= n;
               memmove(p->buffer, p->buffer + n, p->buffered);
            } else if (n < 0 && errno != EAGAIN && errno != EINTR) {
               close_port(p);
            }
         } else if (p->service == 1) {
            char bytes[512];
            ssize_t n = read(p->fd, bytes, sizeof(bytes));

            if (n > 0) {
               gps_input(p, bytes, n);
            } else if (!n || (errno != EAGAIN && errno != EINTR)) {
               close_port(p);
            }
         }
         continue;
      }

      if (p->virtual_modem) {
         modem_ensure_running(p);
         modem_pcm_drain(p);

         if (!p->owner) {
            /* Bounded burst drain: SSTV RGB images can span thousands of
             * 256-byte worker packets. Never block the server event loop,
             * but do not throttle delivery to one packet per 100 ms tick. */
            if (p->fd >= 0) {
               for (unsigned packet = 0; packet < 32; packet++) {
                  unsigned char received[1024];
                  ssize_t n = read(p->fd, received, sizeof(received));
                  if (n > 0) {
                     modem_decode_bytes(p, received, (size_t)n);
                     continue;
                  }
                  if (!n || (errno != EAGAIN && errno != EINTR
#if EWOULDBLOCK != EAGAIN
                             && errno != EWOULDBLOCK
#endif
                             ))
                     modem_failed(p);
                  break;
               }
            }
            continue;
         }

         if (p->fd < 0) {
            reply(p->owner, "closed", p->client_name, p, "worker-unavailable");
            close_port(p);
            continue;
         }
      }

      if (!p->owner) {
         continue;
      }
      active = true;

      if (!allowed(p->owner, p)) {
         reply(p->owner, "closed", p->client_name, p, "permission-revoked");
         close_port(p);
         continue;
      }

      if (p->pending_len) {
         ssize_t n = write(p->fd, p->pending + p->pending_offset, p->pending_len - p->pending_offset);

         if (n > 0) {
            if (p->virtual_modem) {
               modem_log(p, "TX", p->pending + p->pending_offset, n);
            }
            p->pending_offset += n;

            if (p->pending_offset == p->pending_len) {
               p->pending_len = p->pending_offset = 0;
               reply(p->owner, "written", p->client_name, p, NULL);

               if (p->close_pending) {
                  reply(p->owner, "closed", p->client_name, p, NULL);
                  close_port(p);
                  continue;
               }
            }
         } else if (n < 0 && errno != EAGAIN && errno != EINTR) {
            goto failed;
         }
      }

      if (p->buffered < p->buffer_limit) {
         size_t room = p->buffer_limit - p->buffered;

         if (room > RR_SERIAL_BLOCK_MAX) {
            room = RR_SERIAL_BLOCK_MAX;
         }
         ssize_t n = read(p->fd, p->buffer + p->buffered, room);

         if (n > 0) {
            if (p->virtual_modem) {
               modem_log(p, "RX", p->buffer + p->buffered, n);
               modem_decode_bytes(p, p->buffer + p->buffered, (size_t)n);
            }
            p->buffered += n;
         } else if (!n || (errno != EAGAIN && errno != EINTR)) {
            goto failed;
         }
      }

      if (p->rx_pending || !p->buffered) {
         continue;
      }

      if (!rrserver_client_can_send_binary(p->owner) || rr_transport_queued_bytes(p->owner->native_transport) > 65536) {
         continue;
      }
      size_t n = p->buffered;

      if (n > RR_SERIAL_BLOCK_MAX) {
         n = RR_SERIAL_BLOCK_MAX;
      }
      uint8_t *packet = NULL;
      int length = rr_binframe_frame(&packet, RR_BINFRAME_SUBSYS_MODEM, RR_SERIAL_FRAME_CODEC, RR_BINFRAME_DIR_RX, RR_BINFRAME_VFO_NA, RR_BINFRAME_RIG_NA,
                                     p->stream, ++p->rx_seq, 0, p->buffer, n);

      if (length < 0) {
         goto failed;
      }
      int result = rr_transport_send_binary_message(p->owner->native_transport, packet, (size_t)length);
      free(packet);

      if (result != RR_TRANSPORT_OK) {
         p->rx_seq--;
         continue;
      }
      p->rx_pending = true;
      p->buffered -= n;
      memmove(p->buffer, p->buffer + n, p->buffered);
      continue;
   failed:
      reply(p->owner, "closed", p->client_name, p, "device-disconnected");

      if (p->virtual_modem) {
         modem_failed(p);
      }
      close_port(p);
   }

   return active;
}

static void inventory_serial_rows(rrconn_t *client, const char *scope, const char *request, unsigned depth, const rr_inventory_catalog_t *catalog,
                                  const char *parent) {
   serial_discover_usb();

   if (!cfg_get_bool("serial.enable", true)) {
      return;
   }

   for (unsigned i = 0; i < count; i++) {
      struct serial_export *p = &exports[i];

      if (strcmp(scope, p->service ? rrserver_gps_public_scope(p->gps_scope) : "station") || (client && !allowed(client, p))) {
         continue;
      }
      dict *row = rr_inventory_row(request, depth, "serial", p->name, NULL);

      if (!row) {
         continue;
      }

      if (parent && *parent) {
         dict_add(row, "inventory.parent", parent);
      }
      dict_add(row, "inventory.service", p->service == 1 ? "gps-in" : p->service == 2 ? "gps-out" : p->virtual_modem ? "modem" : "serial");
      dict_add(row, "inventory.state", p->service ? "server-local" : p->virtual_modem && p->fd < 0 ? "unavailable" : p->owner ? "busy" : "available");
      char privileges[sizeof(p->name) + 14];
      snprintf(privileges, sizeof(privileges), "serial|serial.%s", p->name);
      dict_add(row, "inventory.access", privileges);
      dict_add(row, "inventory.action", p->service ? "server-config-only" : "/sercom attach <local-name> host:<name>");

      if (catalog) {
         catalog->emit(row, catalog->context);
      } else {
         rr_inventory_send(client, row);
      }
   }
}

static void inventory_serial(const char *event, const char *data, rrconn_t *client, void *user) {
   if (!client || !client->authenticated) {
      return;
   }
   dict *request = json2dict(data);

   if (!request) {
      return;
   }
   inventory_serial_rows(client, dict_get(request, "inventory.scope", ""), dict_get(request, "request.id", ""), dict_get_uint(request, "inventory.depth", 1),
                         NULL, dict_get(request, "inventory.parent", ""));
   dict_free(request);
}

static void inventory_serial_catalog(const char *event, const void *data, size_t length, rrconn_t *client, void *user) {
   if (length != sizeof(rr_inventory_catalog_t)) {
      return;
   }
   const rr_inventory_catalog_t *catalog = data;
   inventory_serial_rows(NULL, catalog->scope, "", 0, catalog, NULL);
}

void rrserver_serial_init(void) {
   const char *key;
   char *value;
   int rank = 0;

   while (cfg && (rank = dict_enumerate(cfg, rank, &key, &value)) >= 0) {
      if (!key || strncmp(key, "serial.", 7) || !strcmp(key, "serial.auto-export-usb") || !value || !*value || !strcmp(value, "none")) {
         continue;
      }

      if (count >= SERIAL_PORTS_MAX || strlen(key + 7) >= 64) {
         continue;
      }
      struct serial_export *p = &exports[count];
      memset(p, 0, sizeof(*p));
      p->fd = p->keeper = -1;
      rr_dsp_worker_init(&p->worker);
      snprintf(p->name, sizeof(p->name), "%s", key + 7);
      p->settings = (rr_serial_settings_t){.baud = strstr(value, "gps-") ? 4800 : 9600, .bits = 8, .parity = 'n', .stops = 1};

      char option[96];
      snprintf(option, sizeof(option), "serial:%s.baud", p->name);
      p->settings.baud = cfg_get_int(option, p->settings.baud);
      snprintf(option, sizeof(option), "serial:%s.mode", p->name);
      const char *mode = cfg_get(option);
      char target[PATH_MAX];

      if ((mode && !rr_serial_mode_parse(mode, &p->settings)) || !rr_serial_spec_parse(value, target, sizeof(target), &p->settings)) {
         Log(LOG_WARN, "serial", "Ignoring invalid serial binding %s", key);
         continue;
      }

      if (!strncmp(target, "serial:", 7) && target[7] == '/') {
         snprintf(p->path, sizeof(p->path), "%s", target + 7);
      } else if (g_str_has_prefix(target, "modem:") && target[6]) {
         p->virtual_modem = true;
         snprintf(p->command, sizeof(p->command), "%s", target + 6);
      } else if (target[0] == '/') {
         snprintf(p->path, sizeof(p->path), "%s", target);
      } else if (!strcmp(target, "gps-in") || !strcmp(target, "gps-out") ||
                 (strlen(target) > 7 &&
                  (!strcmp(target + strlen(target) - 7, ".gps-in") || (strlen(target) > 8 && !strcmp(target + strlen(target) - 8, ".gps-out"))))) {
         const char *dot = strrchr(target, '.');
         const char *service = dot ? dot + 1 : target;
         size_t scope_len = dot ? (size_t)(dot - target) : 7;

         if (scope_len >= sizeof(p->gps_scope)) {
            continue;
         }
         snprintf(p->gps_scope, sizeof(p->gps_scope), "%.*s", (int)scope_len, dot ? target : "station");
         p->service = !strcmp(service, "gps-in") ? 1 : 2;
         snprintf(option, sizeof(option), "serial:%s.gps-output", p->name);
         const char *output = cfg_get(option);

         if (!output) {
            output = cfg_get("gps.output");
         }

         if (p->service == 2 && output && strcmp(output, "position") && strcmp(output, "nmea")) {
            Log(LOG_WARN, "serial", "Invalid GPS output mode for %s", p->name);
            continue;
         }
         p->nmea_output = output && !strcmp(output, "nmea");

         if (p->service == 1) {
            if (rrserver_gps_source_fixed(p->gps_scope)) {
               Log(LOG_INFO, "gps", "%s uses configured coordinates; ignoring GPS input %s", p->gps_scope, p->name);
               continue;
            }
         }
         snprintf(option, sizeof(option), "serial:%s.type", p->name);
         const char *type = cfg_get(option);
         p->pty = !type || !strcmp(type, "pty");

         if (type && strcmp(type, "pty") && strcmp(type, "serial")) {
            continue;
         }
         snprintf(option, sizeof(option), "serial:%s.path", p->name);
         const char *path = cfg_get(option);
         snprintf(p->path, sizeof(p->path), "%s", path ? path : "");

         if (g_str_has_prefix(p->path, "$HOME/") || !strcmp(p->path, "$HOME")) {
            const char *home = getenv("HOME");
            char expanded[PATH_MAX];

            if (!home || !*home || snprintf(expanded, sizeof(expanded), "%s%s", home, p->path + 5) >= (int)sizeof(expanded)) {
               continue;
            }
            snprintf(p->path, sizeof(p->path), "%s", expanded);
         }

         if (!p->path[0]) {
            const char *home = g_get_home_dir();
            char name[sizeof(p->name)];
            memcpy(name, p->name, sizeof(name));
            name[sizeof(name) - 1] = 0;

            if (!home || !*home || snprintf(p->path, sizeof(p->path), "%s/dev/%s", home, name) >= (int)sizeof(p->path)) {
               Log(LOG_WARN, "serial", "Cannot resolve home device path for %s", p->name);
               continue;
            }
         }
      } else {
         continue;
      }
      snprintf(option, sizeof(option), "serial:%s.buffer-bytes", p->name);
      int buffering = cfg_get_int(option, 16384);

      if (buffering < 0 || buffering > 1048576 || (buffering && buffering < 1024)) {
         continue;
      }
      p->buffer_limit = buffering ? buffering : 1024;

      if (p->service) {
         p->buffer = malloc(p->buffer_limit);

         if (!p->buffer) {
            continue;
         }

         if (p->pty) {
            char *dir = g_path_get_dirname(p->path);
            int error = g_mkdir_with_parents(dir, 0755);
            g_free(dir);

            if (!error) {
               p->fd = rr_serial_pty_open(p->path, &p->settings, &p->keeper, p->slave, sizeof(p->slave));
            }
         } else {
            p->fd = rr_serial_device_open(p->path, &p->settings, &p->original);
         }

         if (p->fd < 0) {
            Log(LOG_WARN, "serial", "Cannot open GPS endpoint %s", p->name);
            free(p->buffer);
            p->buffer = NULL;
            continue;
         }
      }

      if (p->virtual_modem) {
         snprintf(option, sizeof(option), "serial:%s.rig", p->name);
         const char *bound = cfg_get(option);

         if (bound && *bound) {
            snprintf(p->modem_rig, sizeof(p->modem_rig), "%s", bound);
         } else if (g_str_has_prefix(p->name, "ttyMODEM")) {
            char suffix[sizeof(p->name)];
            snprintf(suffix, sizeof(suffix), "%s", p->name + strlen("ttyMODEM"));
            snprintf(p->modem_rig, sizeof(p->modem_rig), "rig%s", suffix);
         }
         snprintf(option, sizeof(option), "serial:%s.log", p->name);
         const char *log_path = cfg_get(option);

         if (log_path && *log_path) {
            p->traffic_log = fopen(log_path, "a");

            if (!p->traffic_log) {
               Log(LOG_WARN, "serial.modem", "Cannot open traffic log for %s: %s", p->name, strerror(errno));
            } else {
               setvbuf(p->traffic_log, NULL, _IOLBF, 0);
            }
         }
      }
      p->defaults = p->settings;
      count++;

      if (p->virtual_modem) {
         modem_ensure_running(p);
      }
   }
   serial_discover_usb();
   catalog_token = event_on_binary_token(RR_INVENTORY_CATALOG_EVENT, inventory_serial_catalog, NULL);
   inventory_token = event_on_token(RR_INVENTORY_EVENT, inventory_serial, NULL);
   gps_token = event_on_token("serial.gps.position", gps_output, NULL);
   nmea_token = event_on_token("serial.gps.nmea", gps_output, NULL);
   request_token = event_on_token("serial.request", request, NULL);
   modem_request_token = event_on_token("modem.request", modem_request, NULL);
   closed_token = event_on_token("serial.session.closed", closed, NULL);
   frame_token = event_on_binary_token(RR_SERIAL_FRAME_EVENT, frame, NULL);
}

void rrserver_serial_fini(void) {
   rrserver_serial_modem_pcm_set_output(NULL, NULL);
   for (unsigned i = 0; i < count; i++) {
      close_port(&exports[i]);

      if (exports[i].virtual_modem) {
         rr_dsp_worker_stop(&exports[i].worker);
      }

      if (exports[i].traffic_log) {
         fclose(exports[i].traffic_log);
      }
   }

   count = 0;
   while (sessions) {
      struct serial_session *s = sessions;
      sessions = s->next;
      free(s);
   }
   event_off_token(catalog_token);
   catalog_token = NULL;
   event_off_token(inventory_token);
   inventory_token = NULL;
   event_off_token(gps_token);
   gps_token = NULL;
   event_off_token(nmea_token);
   nmea_token = NULL;
   event_off_token(request_token);
   event_off_token(modem_request_token);
   event_off_token(closed_token);
   event_off_token(frame_token);
   request_token = modem_request_token = closed_token = frame_token = NULL;
}
