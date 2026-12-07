// rrclient/sercom.c: Serial COMmunication over the socket support
//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
// Serial service bindings belong to the common client, independent of GTK/TUI.
#include <ctype.h>
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <limits.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <glib.h>
#include <librustyaxe/core.h>
#include <librustyaxe/event-bus.h>
#include <librustyaxe/transport.h>
#include <librrprotocol/rrprotocol.h>
#include <librrprotocol/ws.serial.h>
#include <rrclient/cat.h>
#include <rrclient/audio.h>
#include <rrclient/sercom.h>
#include <rrclient/local.modem.h>
#include <rrclient/database.h>
#include <rrclient/rrclient.h>
#include <rrclient/objects.h>
#include <rrclient/ui.h>
#include <rrclient/vfo.h>
#include <rrclient/media.h>
#include <rrclient/local.bridge.h>
#include <rrclient/userlist.h>
#include <rrclient/connman.h>

typedef struct serial_binding {
   char name[64], service[96], radio[64];
   char profile[512];
   char focus_room[256];
   char vfo;
   char cat_model[16];
   char cat_timeout;
   int cat_tx_vfo;
   char host_port[64];
   size_t buffer_limit;
   uint8_t stream;
   uint32_t tx_seq, rx_seq;
   bool opening, tx_pending, rx_pending, failed, settings_override, configure_pending, virtual_modem;
   gint64 next_retry_us, open_started_us;
   unsigned retry_seconds;
   rr_serial_settings_t confirmed;
   GByteArray *host_pending;
   rr_serial_settings_t requested, local;
   char buffer[512];
   size_t used;
   bool dropping;
   rr_serial_t *port;
   struct serial_binding *next;
} serial_binding_t;
static serial_binding_t *bindings, *cat_context;
static int pty_directory_lock = -1;
static unsigned vrig_modem_tx[RR_SERCOM_VRIG_MAX], vrig_modem_rx[RR_SERCOM_VRIG_MAX];
static rr_event_token_t serial_wire_token, serial_modem_output_token;
static void serial_modem_input(serial_binding_t *b, const char *data, size_t len) {
   unsigned slot;
   int consumed = 0;
   if (sscanf(b->name, "ttyMODEM%u%n", &slot, &consumed) != 1 || b->name[consumed] || slot >= RR_SERCOM_VRIG_MAX || !vrig_modem_tx[slot]) {
      return;
   }
   while (len) {
      rr_sercom_serial_bytes_t packet = {.modem = vrig_modem_tx[slot]};
      packet.length = (unsigned)MIN(len, sizeof(packet.bytes));
      memcpy(packet.bytes, data, packet.length);
      rr_event_message_t msg = {.name = RR_SERCOM_SERIAL_MODEM_INPUT, .payload = &packet, .length = sizeof(packet)};
      event_emit_message(&msg);
      data += packet.length;
      len -= packet.length;
   }
}

/* Protect the default PTY namespace against concurrent rrclient instances. Clean only symlinks to devpts within HOME/dev, and do so before registering any
 * serial endpoint. A stale link may point at a PTY number that the kernel has reassigned to another program. */
static bool serial_pty_startup_cleanup(void) {
   if (pty_directory_lock >= 0) {
      return true;
   }

   char *dev_dir = g_build_filename(g_get_home_dir(), "dev", NULL);

   if (!dev_dir) {
      return false;
   }

   if (g_mkdir_with_parents(dev_dir, 0755)) {
      Log(LOG_WARN, "serial", "Cannot create %s for virtual serial ports: %s", dev_dir, strerror(errno));

      g_free(dev_dir);

      return false;
   }
   int fd = open(dev_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);

   if (fd < 0) {
      g_free(dev_dir);

      return false;
   }

   if (flock(fd, LOCK_EX | LOCK_NB)) {
      Log(LOG_WARN, "serial", "Another rrclient is using %s, refusing to replace its PTY links", dev_dir);
      close(fd);
      g_free(dev_dir);

      return false;
   }
   DIR *dir = fdopendir(dup(fd));

   if (!dir) {
      close(fd);
      g_free(dev_dir);

      return false;
   }
   struct dirent *entry;
   while ((entry = readdir(dir))) {
      /* Only RustyRig-named terminal symlinks, never physical devices. */
      if (strncmp(entry->d_name, "tty", 3)) {
         continue;
      }
      struct stat st;

      if (fstatat(fd, entry->d_name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISLNK(st.st_mode)) {
         continue;
      }
      char target[PATH_MAX];
      ssize_t n = readlinkat(fd, entry->d_name, target, sizeof(target) - 1);

      if (n < 0) {
         continue;
      }
      target[n] = 0;

      if (strncmp(target, "/dev/pts/", 9)) {
         continue;
      }

      if (unlinkat(fd, entry->d_name, 0) == 0) {
         Log(LOG_INFO, "serial", "Removed old virtual serial link %s/%s -> %s", dev_dir, entry->d_name, target);
      } else {
         Log(LOG_WARN, "serial", "Cannot remove %s/%s: %s", dev_dir, entry->d_name, strerror(errno));
      }
   }
   closedir(dir);
   g_free(dev_dir);
   pty_directory_lock = fd; /* Retain lock for the client lifetime. */

   return true;
}

static rr_event_token_t gps_output_token, serial_message_token, serial_binary_token, modem_message_token;
static rr_event_token_t authorized_token, disconnected_token, auth_error_token, http_error_token;
static GSource *host_timer, *gps_invalid_timer;
static void console_notify(const char *name, const char *bytes, size_t len, bool incoming);
struct rr_sercom_observer {
   char name[64];
   rr_sercom_console_fn callback;
   void *user;
   struct rr_sercom_observer *next;
};
static rr_sercom_observer_t *console_observers;

static void console_connection_status(serial_binding_t *b, const char *status) {
   char message[128];
   snprintf(message, sizeof(message), "%s:%s", b->name, status);
   event_emit("serial.console.connection", NULL, message);
}

static void host_retry(serial_binding_t *b, const char *reason) {
   b->stream = 0;
   b->opening = b->tx_pending = b->rx_pending = false;
   b->open_started_us = 0;
   b->failed = true;

   /* Drop unacknowledged bytes; replaying AT/CAT commands after reconnect could execute them twice on the physical device. */
   if (b->host_pending) {
      g_byte_array_set_size(b->host_pending, 0);
   }
   b->tx_seq = b->rx_seq = 0;
   b->configure_pending = false;
   b->retry_seconds = b->retry_seconds ? MIN(b->retry_seconds * 2, 30u) : 2;
   b->next_retry_us = g_get_monotonic_time() + (gint64)b->retry_seconds * G_USEC_PER_SEC;
   rr_serial_read_enabled(b->port, false);
   console_connection_status(b, reason);
}

static void console_configuration_status(serial_binding_t *b, const char *status) {
   char message[128];
   snprintf(message, sizeof(message), "%s:%s", b->name, status);
   event_emit("serial.console.configuration", NULL, message);
}

static void console_notify(const char *name, const char *bytes, size_t len, bool incoming) {
   for (rr_sercom_observer_t *o = console_observers; o; o = o->next) {
      if (!strcmp(o->name, name)) {
         o->callback(name, bytes, len, incoming, o->user);
      }
   }
}

rr_sercom_observer_t *rr_sercom_observe(const char *name, rr_sercom_console_fn callback, void *user) {
   if (!name || !*name || !callback) {
      return NULL;
   }
   rr_sercom_observer_t *o = calloc(1, sizeof(*o));

   if (!o) {
      return NULL;
   }
   snprintf(o->name, sizeof(o->name), "%s", name);
   o->callback = callback;
   o->user = user;
   o->next = console_observers;
   console_observers = o;

   return o;
}

void rr_sercom_unobserve(rr_sercom_observer_t *observer) {
   rr_sercom_observer_t **p = &console_observers;
   while (*p && *p != observer) {
      p = &(*p)->next;
   }

   if (*p) {
      *p = observer->next;
      free(observer);
   }
}

static bool host_binding(const serial_binding_t *b) {
   return b->host_port[0];
}

static serial_binding_t *binding(const char *name) {
   for (serial_binding_t *b = bindings; b; b = b->next) {
      if (name && !strcmp(name, b->name)) {
         return b;
      }
   }

   return NULL;
}

const char *rr_sercom_binding(const char *name) {
   serial_binding_t *b = binding(name);

   return b ? b->service : NULL;
}

/* Bind host tunnels and CAT commands to their originating server. */
static rrconn_t *binding_connection(const serial_binding_t *b) {
   return b->profile[0] ? rrclient_connection_find(b->profile) : rrclient_connection_context();
}

bool rr_sercom_info(const char *name, rr_sercom_info_t *info) {
   serial_binding_t *b = binding(name);

   if (!b || !info) {
      return false;
   }
   rrconn_t *connection = binding_connection(b);
   const char *state = "Attached";

   if (host_binding(b)) {
      state = b->failed                                   ? "Unavailable — retrying"
              : !connection || !connection->authenticated ? "Server offline"
              : b->stream                                 ? "Connected"
              : b->opening                                ? "Connecting"
                                                          : "Waiting";
   } else if ((b->radio[0] || b->profile[0]) && (!connection || !connection->authenticated)) {
      state = "Server offline";
   }
   *info = (rr_sercom_info_t){b->name, b->service, b->profile, rr_serial_path(b->port), state};

   return true;
}

/* A no-fix epoch is an atomic NMEA batch. GPSP has only lat/lon and validity, so unavailable satellite/altitude/DOP fields remain empty.
 * 'latest' PTY buffering must replace the whole epoch, never one line at a time (which would flush earlier sentences from this same epoch). */
static bool gps_append_nmea(char *dest, size_t capacity, size_t *used, const char *body) {
   unsigned char checksum = 0;

   for (const unsigned char *p = (const unsigned char *)body; *p; p++) {
      checksum ^= *p;
   }

   if (*used >= capacity) {
      return false;
   }
   int n = snprintf(dest + *used, capacity - *used, "$%s*%02X\r\n", body, checksum);

   if (n < 0 || (size_t)n >= capacity - *used) {
      return false;
   }
   *used += (size_t)n;

   return true;
}

static void gps_send_invalid(serial_binding_t *b) {
   time_t now = time(NULL);
   struct tm utc;

   if (!gmtime_r(&now, &utc)) {
      return;
   }
   char clock[16], date[16], body[128], batch[512];
   size_t used = 0;
   strftime(clock, sizeof(clock), "%H%M%S", &utc);
   strftime(date, sizeof(date), "%d%m%y", &utc);
   /* RMC status V and mode N: explicitly invalid with no coordinates. */
   snprintf(body, sizeof(body), "GPRMC,%s,V,,,,,,,%s,,,N", clock, date);

   if (!gps_append_nmea(batch, sizeof(batch), &used, body)) {
      return;
   }
   /* GGA fix quality 0 and satellites 00; no reported DOP or altitude. */
   snprintf(body, sizeof(body), "GPGGA,%s,,,,,0,00,,,,,,,", clock);

   if (!gps_append_nmea(batch, sizeof(batch), &used, body)) {
      return;
   }

   /* GSA mode A, fix type 1 (no fix), empty SV IDs and DOP values. */
   if (!gps_append_nmea(batch, sizeof(batch), &used, "GPGSA,A,1,,,,,,,,,,,,,,,")) {
      return;
   }

   if (rr_serial_write(b->port, batch, used)) {
      console_notify(b->name, batch, used, true);
   }
}

static gboolean gps_invalid_tick(gpointer unused) {
   (void)unused;

   for (serial_binding_t *b = bindings; b; b = b->next) {
      bool floating = !strcmp(b->service, "rig.gps-out") || !strcmp(b->service, "rig.nmea-out");

      if (!floating) {
         continue;
      }

      /* The selected local SDR synthesizes its position from the directory locator. Do not interleave a contradictory no-fix NMEA epoch. */
      if (rrclient_local_bridge_gps_active()) {
         continue;
      }

      if (!b->focus_room[0] || !b->profile[0] || rrclient_connection_state(b->profile) != 1) {
         gps_send_invalid(b);
      }
   }

   return G_SOURCE_CONTINUE;
}

static void host_command(serial_binding_t *b, const char *command);
static void host_sync(serial_binding_t *b);

/* ttyMODEM is an alias for the chosen server modem, independent of rig numbering. Keep existing ttyMODEMN behavior as the default fallback. The selection is
 * per rig and lives in the ordinary client config.
 */
static bool modem_port_valid(const char *name) {
   if (!name || !g_str_has_prefix(name, "ttyMODEM") || !name[8]) {
      return false;
   }

   for (const char *p = name + 8; *p; p++) {
      if (!g_ascii_isdigit(*p)) {
         return false;
      }
   }

   return strlen(name) < 64;
}

static void modem_target(const char *radio, char *target, size_t length) {
   char key[128];
   snprintf(key, sizeof(key), "serial.modem.active.%s", radio);
   const char *selected = cfg_get(key);

   if (modem_port_valid(selected)) {
      snprintf(target, length, "%s", selected);
   } else {
      snprintf(target, length, "ttyMODEM%s", radio + 3);
   }
}

/* A changed selection must close the old stream and discard outstanding application bytes before opening the new one; keep the local PTY stable.
 */
static void modem_switch(serial_binding_t *b, const char *target, bool force) {
   if (!force && !strcmp(b->host_port, target)) {
      return;
   }

   if (b->stream) {
      host_command(b, "close");
   }
   b->stream = 0;
   b->opening = b->tx_pending = b->rx_pending = b->failed = false;
   b->retry_seconds = 0;
   b->next_retry_us = b->open_started_us = 0;

   if (b->host_pending) {
      g_byte_array_set_size(b->host_pending, 0);
   }
   b->tx_seq = b->rx_seq = 0;
   b->used = 0;
   b->dropping = false;
   snprintf(b->host_port, sizeof(b->host_port), "%s", target);
   console_connection_status(b, "CONNECTING");
}

bool rr_sercom_select_modem(const char *port) {
   serial_binding_t *b = binding("ttyMODEM");

   if (!b || strcmp(b->service, "rig.modem") || !modem_port_valid(port) || !g_str_has_prefix(b->radio, "rig")) {
      return false;
   }
   char key[128];
   snprintf(key, sizeof(key), "serial.modem.active.%s", b->radio);
   dict_add(cfg, key, port);
   modem_switch(b, port, false);
   host_sync(b);
   Log(LOG_INFO, "serial.modem", "ttyMODEM on %s now selects %s", b->radio, port);

   return true;
}

/* GUI consumers never touch serial_binding_t or connection state from GTK. The core handles selection and publishes a value-only snapshot.
 */
static void remote_modem_request(const rr_event_message_t *message, void *user) {
   (void)user;

   if (!message || !message->payload || message->length != sizeof(rr_sercom_modem_request_t)) {
      return;
   }
   const rr_sercom_modem_request_t *request = message->payload;
   rr_sercom_modem_snapshot_t snapshot = {0};
   serial_binding_t *b = binding("ttyMODEM");

   if (b && !strcmp(b->service, "rig.modem")) {
      snapshot.attached = true;

      if (memchr(request->target, 0, sizeof(request->target)) && request->target[0]) {
         snapshot.success = rr_sercom_select_modem(request->target);
      } else {
         snapshot.success = true;
      }
      b = binding("ttyMODEM");
      g_strlcpy(snapshot.profile, b->profile, sizeof(snapshot.profile));
      g_strlcpy(snapshot.rig, b->radio, sizeof(snapshot.rig));
      g_strlcpy(snapshot.target, b->host_port, sizeof(snapshot.target));
      rr_sercom_info_t info;

      if (rr_sercom_info("ttyMODEM", &info)) {
         g_strlcpy(snapshot.state, info.state, sizeof(snapshot.state));
      }
   }
   rr_event_message_t result = {.name = RR_SERCOM_MODEM_SNAPSHOT, .payload = &snapshot, .length = sizeof(snapshot)};
   event_emit_message(&result);
}

/* The default PTYs follow the rig room selected by the frontend. Dedicated numbered ports retain their configured server and rig. */
void rr_sercom_focus_room(const char *profile, const char *room) {
   if (!profile || !*profile || !room) {
      return;
   }

   const char *rig = NULL;

   for (const char *p = room; (p = strstr(p, "-rig")) != NULL; p += 4) {
      const char *n = p + 4;

      if (!isdigit((unsigned char)*n)) {
         continue;
      }
      while (isdigit((unsigned char)*n)) {
         n++;
      }

      if (!*n || *n == '.') {
         rig = p + 1;
      }
   }

   if (!rig) {
      return;
   }

   size_t length = 3;
   while (isdigit((unsigned char)rig[length])) {
      length++;
   }

   if (length >= 64) {
      return;
   }
   char alias[64];
   memcpy(alias, rig, length);
   alias[length] = 0;

   for (serial_binding_t *b = bindings; b; b = b->next) {
      /* Only the three unnumbered default PTYs float with the active rig. Numbered ports belong to virtual rig routing. */
      bool cat = !strcmp(b->name, "ttyCAT") && !strcmp(b->service, "rig.cat");
      bool modem = !strcmp(b->name, "ttyMODEM") && !strcmp(b->service, "rig.modem");
      bool gps = !strcmp(b->name, "ttyGPS") && (!strcmp(b->service, "rig.gps-out") || !strcmp(b->service, "rig.nmea-out"));

      if (!cat && !gps && !modem) {
         continue;
      }

      char modem_port[64] = {0};

      if (modem) {
         modem_target(alias, modem_port, sizeof(modem_port));
      }

      if (!strcmp(b->profile, profile) && (gps ? !strcmp(b->focus_room, room) : !strcmp(b->radio, alias) && (!cat || !strcmp(b->focus_room, room))) &&
          (!modem || !strcmp(b->host_port, modem_port))) {
         continue;
      }

      if (modem) {
         modem_switch(b, modem_port, strcmp(b->profile, profile) || strcmp(b->radio, alias));
      }
      /* Never deliver a partial CAT frame to a different rig. */
      b->used = 0;
      b->dropping = false;
      strlcpy(b->profile, profile, sizeof(b->profile));

      if (cat || modem) {
         strlcpy(b->radio, alias, sizeof(b->radio));
      }

      if (cat || gps) {
         strlcpy(b->focus_room, room, sizeof(b->focus_room));
      }

      if (modem) {
         host_sync(b);
      }
      Log(LOG_INFO, "serial", "%s now follows %s on %s", b->name, alias, profile);
   }

   /* After redirecting ttyGPS, immediately publish the new rig's last known NMEA so loggers never retain the previous transmitter site. */
   if (rrclient_connection_find(profile) == rrclient_active_connection()) {
      rrclient_media_emit_gps_for_room(room);
   }
}

/* A vrig output follows commands for its bound rig, not the selected GUI tab.
 * Unbound/other-server PTYs are deliberately excluded.  An accepted command
 * is an intent signal, not proof of RF key-down (same as Local PTT). */
void rr_sercom_vrig_ptt_command(rrconn_t *connection, const char *room, bool raised) {
   if (!connection || !room || !*room) {
      return;
   }
   for (unsigned slot = 0; slot < RR_SERCOM_VRIG_MAX; slot++) {
      char name[32];
      g_snprintf(name, sizeof(name), "ttyCAT%u", slot);
      serial_binding_t *b = binding(name);
      if (!b || !rr_vrig_present(slot) || !b->radio[0] || binding_connection(b) != connection) {
         continue;
      }
      const char *bound_room = b->focus_room;
      if (!bound_room[0]) {
         const dict *radio = rrclient_object_find_alias("rig", NULL, b->radio);
         bound_room = radio ? dict_get((dict *)radio, "object.room", NULL) : NULL;
      }
      if (!bound_room || g_ascii_strcasecmp(bound_room, room)) {
         continue;
      }
      rrclient_routing_ptt_signal_t signal = {.raised = raised};
      g_snprintf(signal.source, sizeof(signal.source), "vrig%u", slot);
      rr_event_message_t message = {.name = RRCLIENT_ROUTING_PTT_SIGNAL, .sender = "core", .payload = &signal, .length = sizeof(signal)};
      event_emit_message(&message);
   }
}

rrconn_t *rr_cat_connection(void) {
   if (!cat_context) {
      return NULL;
   }
   rrconn_t *connection = binding_connection(cat_context);

   return connection && connection->authenticated && connection->is_ws ? connection : NULL;
}

static const dict *cat_radio(void) {
   if (!rr_cat_connection() || !cat_context->radio[0]) {
      return NULL;
   }

   return rrclient_object_find_alias("rig", NULL, cat_context->radio);
}

const char *rr_cat_room(void) {
   if (!rr_cat_connection()) {
      return NULL;
   }

   /* A numbered endpoint is resolved using the catalog of its *own*
    * connection. Never infer its target from the selected global room. */
   if (cat_context->focus_room[0]) {
      return cat_context->focus_room;
   }
   const dict *radio = cat_radio();
   const char *room = radio ? dict_get((dict *)radio, "object.room", NULL) : NULL;

   return room && *room ? room : NULL;
}

static const dict *cat_property(const char *vfo, const char *property) {
   const dict *radio = cat_radio();

   if (!radio) {
      return NULL;
   }
   const char *uuid = dict_get((dict *)radio, "object.uuid", NULL);

   if (vfo) {
      char alias[2] = {vfo[0], '\0'};
      const dict *object = rrclient_object_find_alias("vfo", uuid, alias);

      if (!object) {
         return NULL;
      }
      uuid = dict_get((dict *)object, "object.uuid", NULL);
   }
   const dict *state = rrclient_object_property(uuid, property);

   return state && dict_get_bool((dict *)state, "property.known", false) ? state : NULL;
}

const char *rr_cat_property(const char *vfo, const char *property, const char *fallback) {
   if (!cat_context) {
      return vfo_state_get(vfo, "cat.state.mode", fallback);
   }
   const dict *state = cat_property(vfo, property);

   return state ? dict_get((dict *)state, "property.value", fallback) : fallback;
}

long rr_cat_property_long(const char *vfo, const char *property, long fallback) {
   /* Valid HF dial frequency for Hamlib startup while no rig is attached. This is only a synthetic idle value, never a request to tune a rig. */
   if (cat_context && !strcmp(cat_context->service, "rig.cat") && !cat_context->radio[0] && !strcmp(property, "frequency")) {
      return 14074000L;
   }

   if (!cat_context) {
      const char *key = !strcmp(property, "frequency") ? "cat.state.freq" : !strcmp(property, "width") ? "cat.state.width" : "cat.state.key_speed";

      return vfo_state_get_long(vfo, key, fallback);
   }
   const dict *state = cat_property(vfo, property);

   if (state) {
      long value = dict_get_long((dict *)state, "property.value", fallback);

      if (strcmp(property, "frequency") || value > 0) {
         return value;
      }
   }

   /* Numbered CAT endpoints must never read the selected GUI VFO as a
    * fallback. A missing graph/remote observation is unknown, not another
    * radio's frequency or bandwidth. */
   if (cat_context->profile[0]) {
      return fallback;
   }
   /* A linked/just-selected rig may not have a populated object-property snapshot yet. Prefer its legacy CAT state over reporting 0 Hz. */
   const char *key = !strcmp(property, "frequency") ? "cat.state.freq" : !strcmp(property, "width") ? "cat.state.width" : "cat.state.key_speed";

   return vfo_state_get_long(vfo, key, fallback);
}

bool rr_cat_property_bool(const char *property, bool fallback) {
   if (!cat_context) {
      return vfo_state_get_bool("A", "cat.state.ptt", fallback);
   }

   if (!strcmp(property, "ptt")) {
      const char *room = rr_cat_room();

      for (struct rr_user *u = global_userlist; u; u = u->next) {
         if (u->is_ptt && room && !strcasecmp(u->ptt_room, room)) {
            return true;
         }
      }

      return false;
   }
   const dict *state = cat_property(NULL, property);

   return state ? dict_get_bool((dict *)state, "property.value", fallback) : fallback;
}

/* CAT identity and virtual menu state belong to the PTY binding, not the whole client. Legacy non-PTY callers use a default compatible profile. */
const char *rr_cat_model(void) {
   return cat_context ? cat_context->cat_model : "ft891";
}

char rr_cat_timeout_get(void) {
   return cat_context ? cat_context->cat_timeout : '0';
}

void rr_cat_timeout_set(char value) {
   if (cat_context) {
      cat_context->cat_timeout = value;
   }
}

int rr_cat_tx_vfo_get(void) {
   return cat_context ? cat_context->cat_tx_vfo : 0;
}

void rr_cat_tx_vfo_set(int value) {
   if (cat_context) {
      cat_context->cat_tx_vfo = value;
   }
}

char rr_cat_active_vfo(void) {
   if (!cat_context) {
      return vfo_state_get_active();
   }

   return cat_context->vfo;
}

int rr_cat_serial_reply(const char *data, size_t len) {
   // Replies only go to the requesting endpoint, never every attached port.
   if (!cat_context || !rr_serial_write(cat_context->port, data, len)) {
      return -1;
   }
   console_notify(cat_context->name, data, len, true);

   return (int)len;
}

static void host_command(serial_binding_t *b, const char *command) {
   rrconn_t *connection = binding_connection(b);

   if (!connection || !connection->authenticated || !connection->active || !connection->connected) {
      return;
   }
   dict *d = dict_new();

   if (!d) {
      return;
   }
   char mode[4];
   rr_serial_mode_format(&b->requested, mode);
   dict_add(d, "msg.type", "serial");
   dict_add(d, "serial.cmd", command);
   dict_add(d, "serial.name", b->name);

   if (b->host_port[0]) {
      dict_add(d, "serial.port", b->host_port);
   }

   dict_add_uint(d, "serial.stream", b->stream);

   if (strcmp(command, "open") || b->settings_override) {
      dict_add_uint(d, "serial.baud", b->requested.baud);
      dict_add(d, "serial.mode", mode);
   }

   if (!strcmp(command, "read")) {
      dict_add_uint(d, "serial.seq", b->rx_seq);
   }
   ws_send_dict(NULL, connection, d, WEBSOCKET_OP_TEXT);
   dict_free(d);
}

static bool line_changed(const rr_serial_settings_t *a, const rr_serial_settings_t *b) {
   return a->baud != b->baud || a->bits != b->bits || a->parity != b->parity || a->stops != b->stops;
}

/* RX modem attachment is independent of CAT mode. In particular M-U/M-L, ordinary USB/LSB and FM must not be blocked by a D-U/D-L-only test. PTT/TX permission
 * is enforced separately by rrserver.
 */
static void host_sync(serial_binding_t *b) {
   if (!host_binding(b)) {
      return;
   }
   rr_serial_settings_t observed;

   if (!b->virtual_modem && strcmp(b->service, "rig.modem") && rr_serial_get_settings(b->port, &observed) && line_changed(&observed, &b->local)) {
      b->local = observed;
      b->requested = observed;
      b->settings_override = true;

      if (b->stream) {
         host_command(b, "configure");
      }
   }

   rrconn_t *connection = binding_connection(b);

   if (!connection || !connection->authenticated || !connection->active || !connection->connected) {
      return;
   }

   if (b->failed) {
      if (g_get_monotonic_time() < b->next_retry_us) {
         return;
      }
      b->failed = false;
   }

   if (b->opening && g_get_monotonic_time() - b->open_started_us > 10 * G_USEC_PER_SEC) {
      host_retry(b, "UNAVAILABLE");

      return;
   }

   if (!b->stream) {
      if (!b->opening) {
         b->opening = true;
         b->open_started_us = g_get_monotonic_time();
         console_connection_status(b, "CONNECTING");
         host_command(b, "open");
      }

      return;
   }

   if (b->rx_pending && !rr_serial_pending_bytes(b->port)) {
      b->rx_pending = false;
      host_command(b, "read");
   }

   if (b->tx_pending || !b->host_pending->len) {
      return;
   }

   if (connection->native_transport &&
       (rr_transport_state(connection->native_transport) != RR_TRANSPORT_OPEN || rr_transport_queued_bytes(connection->native_transport) > 65536)) {
      return;
   }
   size_t n = b->host_pending->len;

   if (n > RR_SERIAL_BLOCK_MAX) {
      n = RR_SERIAL_BLOCK_MAX;
   }
   uint8_t *packet = NULL;
   int len = rr_binframe_frame(&packet, RR_BINFRAME_SUBSYS_MODEM, RR_SERIAL_FRAME_CODEC, RR_BINFRAME_DIR_TX, RR_BINFRAME_VFO_NA, RR_BINFRAME_RIG_NA, b->stream,
                               ++b->tx_seq, 0, b->host_pending->data, n);

   if (len < 0) {
      b->tx_seq--;

      return;
   }
   /* Every WebSocket backend exposes rr_transport, including Mongoose. */
   bool sent = connection->native_transport && rr_transport_send_binary_message(connection->native_transport, packet, (size_t)len) == RR_TRANSPORT_OK;
   free(packet);

   if (!sent) {
      b->tx_seq--;

      return;
   }
   g_byte_array_remove_range(b->host_pending, 0, n);
   b->tx_pending = true;
   rr_serial_read_enabled(b->port, b->host_pending->len < b->buffer_limit - 512);
}

static gboolean host_tick(gpointer user) {
   (void)user;

   for (serial_binding_t *b = bindings; b; b = b->next) {
      host_sync(b);
   }

   return G_SOURCE_CONTINUE;
}

/* One RX-only UI identity per authenticated server connection + modem port.
 * These subscriptions do not open serial ports and cannot transmit or key PTT. */
typedef struct {
   rrconn_t *connection;
   char port[64], engine[16], rig[64];
   uint32_t last_seq;
   bool have_seq, chart_ready;
} remote_modem_t;
static remote_modem_t remote_modems[RR_REMOTE_MODEM_SLOTS];

static void remote_modem_reset_slot(unsigned i) {
   unsigned slot = RR_LOCAL_MODEM_MAX + i + 1;
   rr_event_message_t message = {.name = RR_LOCAL_MODEM_REMOTE_RESET, .payload = &slot, .length = sizeof(slot)};
   event_emit_message(&message);
}
static void remote_modem_clear_connection(rrconn_t *connection) {
   if (!connection) {
      return;
   }
   for (unsigned i = 0; i < RR_REMOTE_MODEM_SLOTS; i++) {
      if (remote_modems[i].connection != connection) {
         continue;
      }
      remote_modem_reset_slot(i);
      memset(&remote_modems[i], 0, sizeof(remote_modems[i]));
   }
}
static void remote_modem_command(rrconn_t *connection, const char *cmd, const char *port) {
   if (!connection || !connection->authenticated || !connection->is_ws) {
      return;
   }
   dict *d = dict_new();
   if (!d) {
      return;
   }
   dict_add(d, "msg.type", "modem");
   dict_add(d, "modem.cmd", cmd);
   if (port) {
      dict_add(d, "modem.port", port);
   }
   ws_send_dict(NULL, connection, d, WEBSOCKET_OP_TEXT);
   dict_free(d);
}
static void remote_modem_message(const char *event, const char *json, rrconn_t *connection, void *user) {
   (void)event;
   (void)user;
   if (!connection || !connection->authenticated || !json) {
      return;
   }
   dict *d = json2dict(json);
   if (!d) {
      return;
   }
   const char *cmd = dict_get(d, "modem.cmd", "");
   const char *port = dict_get(d, "modem.port", "");
   const char *engine = dict_get(d, "modem.engine", "unknown");
   if (!strcmp(cmd, "available")) {
      if (*port && strlen(port) < 64) {
         remote_modem_command(connection, "subscribe", port);
      }
      goto done;
   }
   if (!strcmp(cmd, "unsubscribed")) {
      for (unsigned i = 0; i < RR_REMOTE_MODEM_SLOTS; i++) {
         if (remote_modems[i].connection == connection && !strcmp(remote_modems[i].port, port)) {
            remote_modem_reset_slot(i);
            memset(&remote_modems[i], 0, sizeof(remote_modems[i]));
         }
      }
      goto done;
   }
   if (!strcmp(cmd, "subscribed")) {
      if (!*port || strlen(port) >= 64) {
         goto done;
      }
      for (unsigned i = 0; i < RR_REMOTE_MODEM_SLOTS; i++) {
         if (remote_modems[i].connection == connection && !strcmp(remote_modems[i].port, port)) {
            goto done;
         }
      }
      for (unsigned i = 0; i < RR_REMOTE_MODEM_SLOTS; i++) {
         remote_modem_t *m = &remote_modems[i];
         if (m->connection) {
            continue;
         }
         m->connection = connection;
         g_strlcpy(m->port, port, sizeof(m->port));
         g_strlcpy(m->engine, engine, sizeof(m->engine));
         g_strlcpy(m->rig, dict_get(d, "modem.rig", ""), sizeof(m->rig));
         goto done;
      }
      Log(LOG_WARN, "modem", "Remote decoder slot limit reached; cannot show %s", port);
      remote_modem_command(connection, "unsubscribe", port);
      goto done;
   }
   if (strcmp(cmd, "event")) {
      goto done;
   }
   const char *line = dict_get(d, "modem.line", NULL);
   if (!line || !*line || strlen(line) >= RR_LOCAL_MODEM_TEXT || !*port) {
      goto done;
   }
   remote_modem_t *m = NULL;
   unsigned slot_index = 0;
   for (unsigned i = 0; i < RR_REMOTE_MODEM_SLOTS; i++) {
      if (remote_modems[i].connection == connection && !strcmp(remote_modems[i].port, port)) {
         m = &remote_modems[i];
         slot_index = i;
         break;
      }
   }
   if (!m) {
      goto done; /* Never accept unsolicited decoder events. */
   }
   unsigned seq = dict_get_uint(d, "modem.seq", 0);
   if (!seq) {
      goto done;
   }
   if (m->have_seq && seq != m->last_seq + 1) {
      Log(LOG_WARN, "modem", "%s/%s: decoder event sequence gap (%u -> %u)", rrclient_connection_name(connection), port, m->last_seq, seq);
      if (!strcmp(m->engine, "wefax") || !strcmp(m->engine, "sstv")) {
         remote_modem_reset_slot(slot_index);
         m->chart_ready = false;
      }
   }
   m->last_seq = seq;
   m->have_seq = true;
   if (!strcmp(m->engine, "wefax") || !strcmp(m->engine, "sstv")) {
      const bool sstv = !strcmp(m->engine, "sstv");
      if (g_str_has_prefix(line, sstv ? "SSTV_BEGIN " : "WEFAX_BEGIN ")) {
         m->chart_ready = true;
      } else if (g_str_has_prefix(line, sstv ? "SSTV_LINE " : "WEFAX_LINE ") && !m->chart_ready) {
         goto done;
      } else if (g_str_has_prefix(line, sstv ? "SSTV_END " : "WEFAX_END ")) {
         m->chart_ready = false;
      }
   }
   rr_local_modem_decode_t decoded = {.slot = RR_LOCAL_MODEM_MAX + slot_index + 1};
   g_strlcpy(decoded.engine, m->engine, sizeof(decoded.engine));
   const char *profile = rrclient_connection_name(connection);
   g_snprintf(decoded.source, sizeof(decoded.source), "%s/%s", profile ? profile : "remote", m->port);
   g_strlcpy(decoded.mode, dict_get(d, "modem.mode", ""), sizeof(decoded.mode));
   decoded.frequency_hz = dict_get_ulong(d, "modem.frequency_hz", 0);
   g_strlcpy(decoded.line, line, sizeof(decoded.line));
   rr_event_message_t msg = {.name = RR_LOCAL_MODEM_DECODE, .payload = &decoded, .length = sizeof(decoded)};
   event_emit_message(&msg);
done:
   dict_free(d);
}

static void host_connection(const char *event, const char *data, rrconn_t *client, void *user) {
   bool authorized = !strcmp(event, "authorized");
   remote_modem_clear_connection(client);
   if (authorized) {
      remote_modem_command(client, "list", NULL);
   }

   for (serial_binding_t *b = bindings; b; b = b->next) {
      if (host_binding(b) && binding_connection(b) == client) {
         if (authorized && !b->profile[0]) {
            const char *profile = rrclient_connection_name(client);

            if (profile) {
               strlcpy(b->profile, profile, sizeof(b->profile));
            }
         }
         b->stream = 0;
         b->opening = b->tx_pending = b->rx_pending = b->failed = false;
         b->next_retry_us = b->open_started_us = 0;
         b->retry_seconds = 0;
         console_connection_status(b, authorized ? "CONNECTING" : "UNAVAILABLE");
         b->tx_seq = b->rx_seq = 0;

         if (!authorized) {
            g_byte_array_set_size(b->host_pending, 0);
         }
         rr_serial_read_enabled(b->port, true);
         host_sync(b);
      }
   }
}

static void host_message(const char *event, const char *data, rrconn_t *client, void *user) {
   if (client && client != rrclient_connection_context()) {
      return;
   }
   dict *d = json2dict(data);

   if (!d) {
      return;
   }

   if (!strcmp(dict_get(d, "serial.cmd", ""), "available")) {
      ui_print(NULL, "Server serial %s: %u baud %s; /sercom attach <local-name> host:%s", dict_get(d, "serial.port", ""), dict_get_uint(d, "serial.baud", 0),
               dict_get(d, "serial.mode", ""), dict_get(d, "serial.port", ""));
      goto done;
   }

   if (!strcmp(dict_get(d, "serial.cmd", ""), "list-end")) {
      ui_print(NULL, "End of permitted server serial exports");
      goto done;
   }
   serial_binding_t *b = binding(dict_get(d, "serial.name", NULL));

   if (!b || !host_binding(b) || (client && binding_connection(b) != client)) {
      goto done;
   }
   const char *cmd = dict_get(d, "serial.cmd", "");

   if (!strcmp(cmd, "opened")) {
      unsigned stream = dict_get_uint(d, "serial.stream", 0);

      if (b->opening && stream && stream < 256) {
         b->stream = stream;
         b->virtual_modem = !strcmp(dict_get(d, "serial.kind", ""), "modem");
         b->opening = false;
         b->failed = false;
         b->retry_seconds = 0;
         b->next_retry_us = b->open_started_us = 0;
         rr_serial_read_enabled(b->port, true);
         console_connection_status(b, "CONNECTED");
         rr_serial_settings_t actual = b->requested;
         actual.baud = dict_get_uint(d, "serial.baud", actual.baud);
         const char *mode = dict_get(d, "serial.mode", "8n1");

         if (rr_serial_mode_parse(mode, &actual)) {
            if (b->settings_override) {
               if (line_changed(&actual, &b->requested)) {
                  host_command(b, "configure");
               }
            } else {
               b->requested = actual;

               if (!rr_serial_set_settings(b->port, &actual)) {
                  actual.bits = 8;
                  actual.parity = 'n';
                  actual.stops = 1;
                  rr_serial_set_settings(b->port, &actual);
               }
               rr_serial_get_settings(b->port, &b->local);
            }
         }
         host_sync(b);
      }
   } else if (!strcmp(cmd, "configured")) {
      if (!b->configure_pending) {
         goto done;
      }
      b->configure_pending = false;
      rr_serial_settings_t actual = b->requested;
      actual.baud = dict_get_uint(d, "serial.baud", actual.baud);

      if (rr_serial_mode_parse(dict_get(d, "serial.mode", "8n1"), &actual)) {
         b->confirmed = actual;

         if (line_changed(&actual, &b->requested)) {
            b->configure_pending = true;
            host_command(b, "configure");
            console_configuration_status(b, "pending");
         } else {
            console_configuration_status(b, "confirmed");
         }
      }
   } else if (!strcmp(cmd, "written")) {
      if (dict_get_uint(d, "serial.stream", 0) != b->stream) {
         goto done;
      }

      if (b->tx_pending && dict_get_uint(d, "serial.seq", 0) == b->tx_seq) {
         b->tx_pending = false;
         host_sync(b);
      }
   } else if (!strcmp(cmd, "error") || !strcmp(cmd, "closed")) {
      unsigned stream = dict_get_uint(d, "serial.stream", 0);

      if (stream && stream != b->stream) {
         goto done;
      }
      const char *reason = dict_get(d, "serial.error", cmd);

      if (strcmp(b->service, "rig.modem") || (strcmp(reason, "not-found") && strcmp(reason, "forbidden-device"))) {
         Log(LOG_WARN, "serial", "%s: %s", b->name, reason);
      }

      if (!strcmp(dict_get(d, "serial.error", ""), "settings-failed")) {
         b->configure_pending = false;
         console_configuration_status(b, "rejected");
      }

      if (strcmp(dict_get(d, "serial.error", ""), "settings-failed")) {
         host_retry(b, "UNAVAILABLE");
      }
   }
done:
   dict_free(d);
}

static void host_frame(const char *event, const void *data, size_t len, rrconn_t *client, void *user) {
   if (!client || !client->authenticated) {
      return;
   }
   struct rr_binframe f;

   if (rr_binframe_parse(data, len, &f) || !rr_serial_frame_valid(&f) || f.hdr.direction != RR_BINFRAME_DIR_RX || len != RR_BINFRAME_HDR_LEN + f.len) {
      return;
   }

   for (serial_binding_t *b = bindings; b; b = b->next) {
      if (host_binding(b) && binding_connection(b) == client && b->stream == f.hdr.stream) {
         if (b->rx_pending || f.hdr.seq != b->rx_seq + 1 || !rr_serial_write(b->port, (const char *)f.data, f.len)) {
            Log(LOG_WARN, "serial", "%s: invalid serial stream sequence or blocked output", b->name);
            host_command(b, "close");
            host_retry(b, "UNAVAILABLE");

            return;
         }
         console_notify(b->name, (const char *)f.data, f.len, true);
         b->rx_seq = f.hdr.seq;
         b->rx_pending = true;

         return;
      }
   }
}

static const char *gps_service(const serial_binding_t *b) {
   const char *dot = strrchr(b->service, '.');

   return dot ? dot + 1 : b->service;
}

static bool gps_scope(const serial_binding_t *b, char *scope, size_t capacity) {
   const char *dot = strrchr(b->service, '.');

   if (!dot) {
      snprintf(scope, capacity, "active");

      return true;
   }
   size_t len = dot - b->service;

   if (len >= capacity) {
      return false;
   }
   memcpy(scope, b->service, len);
   scope[len] = '\0';

   /* rig0 is the floating active-rig alias, consistent with CAT. Explicit rigN (N > 0) and station routes remain pinned. */
   if (!strcmp(scope, "rig")) {
      snprintf(scope, capacity, "active");
   }

   return true;
}

static void gps_outputs_changed(void) {
   char scopes[1024] = "";

   for (serial_binding_t *b = bindings; b; b = b->next) {
      if (!strcmp(gps_service(b), "gps-out") || !strcmp(gps_service(b), "nmea-out")) {
         char scope[64];
         gps_scope(b, scope, sizeof(scope));

         if (strlen(scopes) + strlen(scope) + 7 < sizeof(scopes)) {
            if (!strcmp(gps_service(b), "nmea-out")) {
               strcat(scopes, "nmea:");
            }
            strcat(scopes, scope);
            strcat(scopes, " ");
         }
      }
   }

   event_emit("serial.gps.outputs.changed", NULL, scopes);
}

static void gps_output(const char *event, const char *data, rrconn_t *client, void *user) {
   dict *d = data && data[0] == '{' ? json2dict(data) : NULL;
   const char *sentence = d ? dict_get(d, "gps.nmea", NULL) : data;
   const char *source = d ? dict_get(d, "gps.source", "station") : "active";
   bool selected = d && dict_get_bool(d, "gps.selected", false);

   if (rr_nmea_valid(sentence)) {
      char frame[516];
      int len = snprintf(frame, sizeof(frame), "%s\r\n", sentence);

      for (serial_binding_t *b = bindings; b; b = b->next) {
         if (!strcmp(gps_service(b), "gps-out") || !strcmp(gps_service(b), "nmea-out")) {
            /* An unbound numbered vRig never follows the focused radio. */
            if (!strcmp(b->service, "vrig.gps-out")) continue;
            /* A floating GPS port accepts whichever NMEA representation its rig advertises: original NMEA or synthesized RMC. */
            if (d && strcmp(b->service, "rig.gps-out") && dict_get_bool(d, "gps.raw", false) != !strcmp(gps_service(b), "nmea-out")) {
               continue;
            }
            char scope[64];
            gps_scope(b, scope, sizeof(scope));

            const char *uuid = d ? dict_get(d, "gps.channel-uuid", "") : "";
            const char *control_room = d ? dict_get(d, "gps.control-room", "") : "";

            if (*uuid && b->profile[0] && binding_connection(b) != rrclient_connection_context()) {
               continue;
            }
            bool floating = !strcmp(b->service, "rig.gps-out") || !strcmp(b->service, "rig.nmea-out");

            bool deliver = false;

            if (floating) {
               /* The unnumbered ttyGPS follows the frontend's selected rig. Room names are advisory: media already marks the active stream, and some GPS
                * channels advertise a different room alias than the focused VFO. */
               deliver = b->focus_room[0] && *control_room ? ws_room_same_rig(b->focus_room, control_room) || selected : selected;
            } else {
               deliver = !strcmp(scope, source) || (*uuid && !strcmp(scope, uuid)) || (!strcmp(scope, "active") && selected);
            }

            if (deliver && rr_serial_write(b->port, frame, len)) {
               console_notify(b->name, frame, (size_t)len, true);
            }
         }
      }
   }

   if (d) {
      dict_free(d);
   }
}

/* CAT originates from background software, not an interactive user action. Do not forward writes until the selected rig actually advertises the addressed VFO.
 * Reads remain available for Hamlib initialization. */
static bool cat_target_ready(serial_binding_t *b, const char *cmd) {
   if (!b->radio[0] || !rr_cat_connection() || !rr_cat_room()) {
      return false;
   }
   const dict *radio = rrclient_object_find_alias("rig", NULL, b->radio);

   if (!radio) {
      return false;
   }
   const char *uuid = dict_get((dict *)radio, "object.uuid", NULL);

   if (!uuid || !*uuid) {
      return false;
   }
   const char *alias = !strncmp(cmd, "FB", 2) || !strncmp(cmd, "MD1", 3) ? "B" : "A";

   return rrclient_object_find_alias("vfo", uuid, alias) != NULL;
}

static void serial_cat_parse(void *data) {
   serial_binding_t *previous = cat_context;
   cat_context = data;

   /* A floating PTY without a selected rig offers read-only emulation. Allow known read queries; never forward CAT setters/PTT unbound. */
   if (!strcmp(cat_context->service, "rig.cat") && !cat_context->radio[0]) {
      const char *cmd = cat_context->buffer;
      bool query = (!strcmp(cmd, "FA") || !strcmp(cmd, "FB") || !strcmp(cmd, "IF") || !strcmp(cmd, "ID") || !strcmp(cmd, "TX") || !strcmp(cmd, "FT") ||
                    (!strncmp(cmd, "FT", 2) && strlen(cmd) == 3 && cmd[2] >= '0' && cmd[2] <= '3') || (!strncmp(cmd, "BS", 2) && strlen(cmd) == 4) ||
                    !strcmp(cmd, "MD") || !strcmp(cmd, "MD0") || !strcmp(cmd, "MD1") || !strcmp(cmd, "EX032") ||
                    (!strncmp(cmd, "EX032", 5) && strlen(cmd) == 6 && cmd[5] >= '0' && cmd[5] <= '3') || !strcmp(cmd, "AI") || !strcmp(cmd, "NA0") ||
                    !strcmp(cmd, "NA1"));

      if (!query) {
         Log(LOG_WARN, "cat", "UNSUPPORTED/IGNORED CAT while ttyCAT has no selected rig: '%s' (no reply; setters blocked)", cmd);
         cat_context = previous;

         return;
      }
   }
   /* Writes from WSJT-X can arrive before Explorer/rig VFO mapping does. Swallow those probes locally instead of provoking user-facing errors. */
   const char *cmd = cat_context->buffer;
   bool setter = (!strncmp(cmd, "FA", 2) && strlen(cmd) > 2) || (!strncmp(cmd, "FB", 2) && strlen(cmd) > 2) || (!strncmp(cmd, "MD", 2) && strlen(cmd) > 3) ||
                 (!strncmp(cmd, "TX", 2) && strlen(cmd) > 2);

   if (setter && !cat_target_ready(cat_context, cmd)) {
      Log(LOG_DEBUG, "cat", "Ignoring CAT setter until VFO is available: %s", cmd);
      cat_context = previous;

      return;
   }

   /* Reject all disconnected CAT commands, including PTT. In particular a null client must not trigger send helpers' default routing. */
   if (!rr_cat_connection() || !rr_cat_room()) {
      Log(LOG_DEBUG, "cat", "%s: CAT target offline/unresolved", cat_context->name);
      cat_context = previous;

      return;
   }
   rr_cat_parse_line(cat_context->buffer);
   cat_context = previous;
}

static void receive(rr_serial_t *port, const char *data, size_t len, void *user) {
   serial_binding_t *b = user;
   (void)port;
   console_notify(b->name, data, len, !strcmp(b->service, "local.raw"));

   if (!strcmp(b->service, "local.raw")) {
      return;
   }
   if (!strcmp(b->service, "vrig.modem")) {
      serial_modem_input(b, data, len);
      return;
   }

   if (host_binding(b)) {
      if (b->failed) {
         return;
      }
      g_byte_array_append(b->host_pending, (const guint8 *)data, len);

      if (b->host_pending->len >= b->buffer_limit - 512) {
         rr_serial_read_enabled(b->port, false);
      }
      host_sync(b);

      return;
   }
   /* The permanent ttyCAT endpoint must parse CAT even before a rig is selected; otherwise Hamlib times out during startup. */
   bool cat = b->radio[0] != '\0' || !strcmp(b->service, "rig.cat");

   if (!cat && strcmp(gps_service(b), "gps-in")) {
      return;
   }

   for (size_t i = 0; i < len; i++) {
      char ch = data[i];
      bool end = cat ? ch == ';' : ch == '\n' || ch == '\r';

      if (end) {
         if (!b->dropping && b->used) {
            b->buffer[b->used] = '\0';

            if (cat) {
               rrclient_connection_dispatch(binding_connection(b), serial_cat_parse, b);
            } else if (rr_nmea_valid(b->buffer)) {
               // Synchronous event payload; GPS consumers subscribe with event_on().
               if (strchr(b->service, '.')) {
                  dict *d = dict_new();

                  if (d) {
                     char scope[64];
                     gps_scope(b, scope, sizeof(scope));
                     dict_add(d, "gps.source", scope);
                     dict_add(d, "gps.nmea", b->buffer);
                     dict_add_bool(d, "gps.selected", !strcmp(scope, "active"));
                     event_emit_dict("serial.gps.input", NULL, d);
                     event_emit_dict("serial.gps.output", NULL, d);
                     dict_free(d);
                  }
               } else {
                  event_emit("serial.gps.input", NULL, b->buffer);
                  event_emit("serial.gps.output", NULL, b->buffer);
               }
            }
         }
         b->used = 0;
         b->dropping = false;
      } else if (!cat && ((unsigned char)ch < 32 || (unsigned char)ch > 126)) {
         b->used = 0;
         b->dropping = true;
      } else if (ch != '\r' && ch != '\n' && !b->dropping) {
         if (b->used + 1 >= sizeof(b->buffer)) {
            b->used = 0;
            b->dropping = true;
         } else {
            b->buffer[b->used++] = ch;
         }
      }
   }
}

bool rr_sercom_line_settings(const char *name, rr_serial_settings_t *settings) {
   serial_binding_t *b = binding(name);

   if (!b || !settings) {
      return false;
   }

   if (host_binding(b)) {
      if (b->virtual_modem) {
         return false;
      }
      *settings = b->requested;

      return true;
   }

   if (strcmp(b->service, "local.raw")) {
      return false;
   }

   return rr_serial_get_settings(b->port, settings);
}

bool rr_sercom_set_line_settings(const char *name, const rr_serial_settings_t *settings) {
   serial_binding_t *b = binding(name);

   if (!b || !settings) {
      return false;
   }

   if (host_binding(b)) {
      if (b->virtual_modem) {
         return false;
      }
      rrconn_t *connection = binding_connection(b);

      if (!connection || !connection->authenticated || !b->stream || b->failed) {
         return false;
      }
      /* These settings belong to the server's physical serial port. Do not change the local PTY speed to simulate network baud. */
      b->requested = *settings;
      b->settings_override = true;
      b->configure_pending = true;
      host_command(b, "configure");
      console_configuration_status(b, "pending");

      return true; /* queued; server responds configured or settings-failed */
   }

   if (strcmp(b->service, "local.raw")) {
      return false;
   }

   return rr_serial_set_settings(b->port, settings);
}

/* Feed the same protocol path as a local serial device. No PTY is required for the GUI/TUI console to send commands to a backend service. */
bool rr_sercom_console_send(const char *name, const char *bytes, size_t len) {
   serial_binding_t *b = binding(name);

   if (!b || !bytes || !len || len > 65536) {
      return false;
   }
   const char *kind = gps_service(b);

   if (!strcmp(kind, "gps-out") || !strcmp(kind, "nmea-out")) {
      return false; /* receive-only service; independent of frontend */
   }

   if (!strcmp(b->service, "local.raw")) {
      if (!rr_serial_write(b->port, bytes, len)) {
         return false;
      }
      console_notify(b->name, bytes, len, false);

      return true;
   }

   if (host_binding(b) && (!b->host_pending || b->failed || b->host_pending->len + len >= b->buffer_limit - 512)) {
      return false;
   }
   /* CAT and GPS input use the normal framing/parser, host tunnels use host_pending with existing acknowledgement-based flow control. */
   receive(b->port, bytes, len, b);

   return true;
}

static bool name_valid(const char *name) {
   if (!name || !*name || strlen(name) >= 64) {
      return false;
   }

   for (const char *p = name; *p; p++) {
      if (!isalnum((unsigned char)*p) && *p != '_' && *p != '-') {
         return false;
      }
   }

   return true;
}

static bool service_radio(const char *service, char *radio, size_t len) {
   size_t n = service ? strlen(service) : 0;

   if (n <= 4 || n >= len + 4 || strcmp(service + n - 4, ".cat")) {
      return false;
   }
   memcpy(radio, service, n - 4);
   radio[n - 4] = '\0';

   if (!strcmp(radio, "rig")) {
      return true; /* floating CAT alias */
   }

   if (strncmp(radio, "rig", 3) || !isdigit((unsigned char)radio[3])) {
      return false;
   }

   for (const char *p = radio + 3; *p; p++) {
      if (!isdigit((unsigned char)*p)) {
         return false;
      }
   }

   return true;
}

/* Numbered local exports are reserved for graph-owned virtual rigs.
 * Reserve even out-of-range numbers so they cannot masquerade as a vrig. */
static bool vrig_reserved_name(const char *name) {
   const char *prefixes[] = {"ttyCAT", "ttyGPS", "ttyMODEM"};
   if (!name) {
      return false;
   }
   for (unsigned i = 0; i < G_N_ELEMENTS(prefixes); i++) {
      if (g_str_has_prefix(name, prefixes[i])) {
         const char *p = name + strlen(prefixes[i]);
         if (!*p) {
            continue;
         }
         while (g_ascii_isdigit(*p)) {
            p++;
         }
         if (!*p) {
            return true;
         }
      }
   }
   return false;
}

static bool serial_attach(const char *name, const char *service, const char *device, const char *vrig_profile) {
   if (vrig_reserved_name(name) && (!vrig_profile || !*vrig_profile)) {
      Log(LOG_WARN, "serial", "%s is reserved for virtual rig routing", name);
      return false;
   }
   if (!name_valid(name) || !service || strlen(service) >= 96 || binding(name)) {
      return false;
   }
   serial_binding_t *b = calloc(1, sizeof(*b));

   if (!b) {
      return false;
   }
   snprintf(b->name, sizeof(b->name), "%s", name);
   b->cat_timeout = '0';
   char model_key[128];
   snprintf(model_key, sizeof(model_key), "serial:%s.cat-model", name);
   const char *cat_model = cfg_get(model_key);

   if (!cat_model || !*cat_model) {
      cat_model = "ft891";
   }

   if (strcmp(cat_model, "ft891") && strcmp(cat_model, "ft991a")) {
      Log(LOG_WARN, "serial", "%s: unknown CAT model '%s'; using ft891", name, cat_model);
      cat_model = "ft891";
   }
   strlcpy(b->cat_model, cat_model, sizeof(b->cat_model));
   char key[128];
   snprintf(key, sizeof(key), "serial:%s.baud", name);
   int baud = cfg_get_int(key, (strstr(service, "gps-") || strstr(service, "nmea-")) ? 4800 : 9600);
   b->settings_override = strchr(service, '@') || cfg_get(key);
   b->requested = (rr_serial_settings_t){.baud = baud, .bits = 8, .parity = 'n', .stops = 1};
   snprintf(key, sizeof(key), "serial:%s.mode", name);
   const char *mode = cfg_get(key);

   if (mode) {
      b->settings_override = true;
   }

   if ((mode && !rr_serial_mode_parse(mode, &b->requested)) || !rr_serial_spec_parse(service, b->service, sizeof(b->service), &b->requested)) {
      goto failed;
   }
   baud = b->requested.baud;

   if (!service_radio(b->service, b->radio, sizeof(b->radio)) && strcmp(gps_service(b), "gps-in") && strcmp(gps_service(b), "gps-out") &&
       strcmp(gps_service(b), "nmea-out") && strncmp(b->service, "host:", 5) && strcmp(b->service, "local.raw") && strcmp(b->service, "rig.modem") &&
       strcmp(b->service, "vrig.modem")) {
      goto failed;
   }

   if (!strcmp(b->service, "rig.modem")) {
      snprintf(b->host_port, sizeof(b->host_port), "ttyMODEM0");
   }

   if (!strncmp(b->service, "host:", 5)) {
      if (!name_valid(b->service + 5)) {
         goto failed;
      }
      snprintf(b->host_port, sizeof(b->host_port), "%s", b->service + 5);
   }

   if (host_binding(b) || b->radio[0] || (vrig_profile && *vrig_profile) ||
       !strcmp(gps_service(b), "gps-out") || !strcmp(gps_service(b), "nmea-out")) {
      const char *profile = vrig_profile ? vrig_profile : rrclient_connection_name(rrclient_active_connection());

      if (profile) {
         strlcpy(b->profile, profile, sizeof(b->profile));
      }
   }
   char path[PATH_MAX];
   snprintf(key, sizeof(key), "serial:%s.vfo", name);
   const char *vfo = cfg_get(key);
   b->vfo = vfo && *vfo ? vfo[0] : 'A';

   if (b->vfo < 'A' || b->vfo > 'Z' || (vfo && vfo[0] && vfo[1])) {
      goto failed;
   }
   snprintf(key, sizeof(key), "serial:%s.type", name);
   const char *type = cfg_get(key);
   bool pty = device ? false : !type || !strcmp(type, "pty");

   if (!strcmp(b->service, "local.raw") && !device && (!type || strcmp(type, "serial"))) {
      goto failed;
   }

   if (type && strcmp(type, "pty") && strcmp(type, "serial") && strcmp(type, "file")) {
      goto failed;
   }

   if (type && !strcmp(type, "file") && (device || (!host_binding(b) && strcmp(gps_service(b), "gps-out") && strcmp(gps_service(b), "nmea-out")))) {
      errno = EINVAL;
      goto failed;
   }
   snprintf(key, sizeof(key), "serial:%s.path", name);
   const char *configured = device ? device : cfg_get(key);

   /* The floating CAT endpoint has a stable identity: ttyCAT. The old cat.pty.path setting belongs to the legacy numbered endpoint and must not silently
    * redirect the floating symlink to ttyCAT0. Operators may still override the floating path explicitly with serial:ttyCAT.path. */

   if (!configured) {
      int written = snprintf(path, sizeof(path), "%s/dev/%s", g_get_home_dir(), name);

      if (written < 0 || (size_t)written >= sizeof(path)) {
         goto failed;
      }
   } else {
      const char *home = g_get_home_dir();
      char *expanded = NULL;

      if (g_str_has_prefix(configured, "$HOME/")) {
         expanded = g_build_filename(home, configured + 6, NULL);
      } else if (!strcmp(configured, "$HOME")) {
         expanded = g_strdup(home);
      } else {
         expanded = expand_path(configured);
      }

      if (!expanded || strlen(expanded) >= sizeof(path)) {
         free(expanded);
         goto failed;
      }
      snprintf(path, sizeof(path), "%s", expanded);
      free(expanded);
   }

   if (pty) {
      char *dir = g_path_get_dirname(path);
      int error = g_mkdir_with_parents(dir, 0755);
      g_free(dir);

      if (error) {
         goto failed;
      }
   }
   snprintf(key, sizeof(key), "serial:%s.buffer-bytes", name);
   int buffering = cfg_get_int(key, host_binding(b) ? 65536 : 8192);

   if (buffering < 0 || buffering > 1048576) {
      goto failed;
   }
   b->buffer_limit = buffering ? buffering : 1024;

   if (b->buffer_limit < 1024) {
      goto failed;
   }

   if (host_binding(b)) {
      b->host_pending = g_byte_array_new();
   }
   b->port = !device && type && !strcmp(type, "file") ? rr_serial_open_file(name, path) : rr_serial_open(name, pty, path, b->requested.baud, receive, b);

   if (!b->port) {
      goto failed;
   }
   rr_serial_set_buffer_limit(b->port, b->buffer_limit);
   snprintf(key, sizeof(key), "serial:%s.output.policy", name);
   const char *output_policy = cfg_get(key);

   if (!output_policy || !*output_policy) {
      output_policy = (!strcmp(gps_service(b), "gps-out") || !strcmp(gps_service(b), "nmea-out")) ? "latest" : "ordered";
   }
   rr_serial_output_policy_t policy;

   if (!strcmp(output_policy, "latest")) {
      policy = RR_SERIAL_OUTPUT_LATEST;
   } else if (!strcmp(output_policy, "drop")) {
      policy = RR_SERIAL_OUTPUT_DROP;
   } else if (!strcmp(output_policy, "ordered")) {
      policy = RR_SERIAL_OUTPUT_ORDERED;
   } else {
      Log(LOG_WARN, "serial", "%s: invalid output.policy '%s' (expected ordered, latest, drop)", name, output_policy);
      rr_serial_close(b->port);
      b->port = NULL;
      errno = EINVAL;
      goto failed;
   }
   rr_serial_set_output_policy(b->port, policy);

   if (!rr_serial_set_settings(b->port, &b->requested) && !pty) {
      rr_serial_close(b->port);
      goto failed;
   }
   rr_serial_get_settings(b->port, &b->local);
   b->next = bindings;
   bindings = b;
   Log(LOG_INFO, "serial", "%s (%s) attached to %s", name, path, service);
   host_sync(b);
   gps_outputs_changed();

   /* The terminal may have been opened before this local PTY existed. Host tunnels publish their own state through host_sync(); local endpoints need an
    * explicit attach notification. */
   if (!host_binding(b)) {
      console_connection_status(b, "CONNECTED");
   }

   return true;
failed:
   Log(LOG_WARN, "serial", "Cannot attach %s to %s: %s", name, service, strerror(errno));

   if (b->host_pending) {
      g_byte_array_unref(b->host_pending);
   }
   free(b);

   return false;
}

bool rr_sercom_attach(const char *name, const char *service, const char *device) {
   return serial_attach(name, service, device, NULL);
}

static bool serial_disconnect(const char *name) {
   serial_binding_t **link = &bindings;
   while (*link && strcmp((*link)->name, name)) {
      link = &(*link)->next;
   }

   if (!*link) {
      return false;
   }
   serial_binding_t *b = *link;
   /* A removed/rebound CAT endpoint must not leave its PTT output HIGH. */
   unsigned vrig_slot = 0;
   int consumed = 0;
   if (sscanf(b->name, "ttyCAT%u%n", &vrig_slot, &consumed) == 1 && consumed && !b->name[consumed] && vrig_slot < RR_SERCOM_VRIG_MAX) {
      rrclient_routing_ptt_signal_t signal = {.raised = false};
      g_snprintf(signal.source, sizeof(signal.source), "vrig%u", vrig_slot);
      rr_event_message_t message = {.name = RRCLIENT_ROUTING_PTT_SIGNAL, .sender = "core", .payload = &signal, .length = sizeof(signal)};
      event_emit_message(&message);
   }
   *link = b->next;

   if (host_binding(b)) {
      host_command(b, "close");
   }
   console_connection_status(b, "UNAVAILABLE");
   rr_serial_close(b->port);

   if (b->host_pending) {
      g_byte_array_unref(b->host_pending);
   }
   free(b);
   gps_outputs_changed();

   return true;
}

bool rr_sercom_disconnect(const char *name) {
   if (vrig_reserved_name(name)) {
      Log(LOG_WARN, "serial", "%s must be disconnected through virtual rig routing", name);
      return false;
   }
   return serial_disconnect(name);
}

/* Store numbered, pinned PTYs as real serial attachments. Their profile is independent of the GUI-selected rrclient connection. */
static rr_event_token_t remote_modem_token, vrig_bind_token;
bool rr_vrig_present(unsigned slot) {
   if (slot >= RR_SERCOM_VRIG_MAX) {
      return false;
   }
   char key[96];
   g_snprintf(key, sizeof(key), "routing.vrig.%u.present", slot);
   char *value = rrclient_database_setting_get(key);
   if (value) {
      bool present = !strcmp(value, "true");
      g_free(value);
      return present;
   }
   /* Old releases displayed eight unconditional placeholders. Import only
    * slots with actual saved connections or an enabled export. */
   const char *fields[] = {"cat.profile", "gps.profile", "profile", "modem.tx", "modem.rx"};
   for (unsigned i = 0; i < G_N_ELEMENTS(fields); i++) {
      g_snprintf(key, sizeof(key), "serial.vrig.%u.%s", slot, fields[i]);
      value = rrclient_database_setting_get(key);
      bool present = value && *value && strcmp(value, "0");
      g_free(value);
      if (present) {
         return true;
      }
   }
   g_snprintf(key, sizeof(key), "audio.vrig.%u.export", slot);
   value = rrclient_database_setting_get(key);
   bool present = value && !strcmp(value, "true");
   g_free(value);
   if (present) {
      return true;
   }
   g_snprintf(key, sizeof(key), "audio.vrig.%u.rx.source", slot);
   value = rrclient_database_setting_get(key);
   present = value && *value;
   g_free(value);
   if (present) {
      return true;
   }
   for (unsigned i = 0; i < 32; i++) {
      for (unsigned tx = 0; tx < 2; tx++) {
         g_snprintf(key, sizeof(key), "audio.vrig.%u.%s.source.%u", slot, tx ? "tx" : "rx", i);
         value = rrclient_database_setting_get(key);
         present = value && *value;
         g_free(value);
         if (present) {
            return true;
         }
      }
   }
   return false;
}
void rr_vrig_block_request(const rr_vrig_block_request_t *request) {
   if (request) {
      event_emit_message(&(rr_event_message_t){.name = RR_VRIG_BLOCK_REQUEST, .payload = request, .length = sizeof(*request)});
   }
}
static bool vrig_valid(const char *rig) {
   if (!rig || strncmp(rig, "rig", 3) || !rig[3]) {
      return false;
   }

   for (const char *p = rig + 3; *p; p++) {
      if (!g_ascii_isdigit(*p)) {
         return false;
      }
   }

   return true;
}

/* Explicit empty settings suppress the legacy paired binding after disconnect.
 * A missing per-pin setting inherits the old configuration. */
static char *vrig_setting(unsigned slot, unsigned pin, const char *field) {
   char *key = g_strdup_printf("serial.vrig.%u.%s.%s", slot, pin ? "gps" : "cat", field);
   char *value = rrclient_database_setting_get(key);
   g_free(key);
   if (!value) {
      key = g_strdup_printf("serial.vrig.%u.%s", slot, field);
      value = rrclient_database_setting_get(key);
      g_free(key);
   }
   return value;
}

static void vrig_save(unsigned slot, unsigned pin, const char *field, const char *value) {
   char *key = g_strdup_printf("serial.vrig.%u.%s.%s", slot, pin ? "gps" : "cat", field);
   rrclient_database_setting_set(key, value);
   g_free(key);
}

/* Only persisted graph bindings may create numbered exports. The bound
 * profile is installed before opening the port or notifying observers. */
static bool vrig_removed(unsigned slot) {
   char key[80];
   g_snprintf(key, sizeof(key), "routing.vrig.%u.present", slot);
   char *saved = rrclient_database_setting_get(key);
   bool removed = saved && !strcmp(saved, "false");
   g_free(saved);
   return removed;
}
/* Create stable CAT/GPS exports when the block exists, even before wiring.
 * The dummy profile deliberately resolves to no connection; an unbound
 * numbered PTY must never follow the foreground radio or accept PTT. */
bool rr_sercom_vrig_ensure_ports(unsigned slot) {
   if (slot >= RR_SERCOM_VRIG_MAX || !rr_vrig_present(slot)) return false;
   bool ok = true;
   for (unsigned j = 0; j < 2; j++) {
      char name[32];
      g_snprintf(name, sizeof(name), "tty%s%u", j ? "GPS" : "CAT", slot);
      if (!binding(name) && !serial_attach(name, j ? "vrig.gps-out@4800" : "rig.cat@38400",
                                           NULL, "vrig-unbound")) {
         Log(LOG_WARN, "serial", "vrig%u: unable to export %s", slot, name);
         ok = false;
      }
   }
   return ok;
}
static bool vrig_restore(void) {
   bool ok = true;
   for (unsigned i = 0; i < RR_SERCOM_VRIG_MAX; i++) {
      if (vrig_removed(i)) {
         continue;
      }
      for (unsigned j = 0; j < 2; j++) {
         char *profile = vrig_setting(i, j, "profile");
         char *rig = vrig_setting(i, j, "rig");
         if (profile && *profile && vrig_valid(rig)) {
            char name[32], service[96];
            g_snprintf(name, sizeof(name), "tty%s%u", j ? "GPS" : "CAT", i);
            g_snprintf(service, sizeof(service), "%s.%s@%u", rig, j ? "gps-out" : "cat", j ? 4800 : 38400);
            if (!binding(name) && !serial_attach(name, service, NULL, profile)) {
               ok = false;
            }
         }
         g_free(profile);
         g_free(rig);
      }
      if (rr_vrig_present(i) && !rr_sercom_vrig_ensure_ports(i)) ok = false;
   }
   return ok;
}

static void vrig_bind_request(const rr_event_message_t *message, void *unused) {
   (void)unused;
   rr_sercom_vrig_bind_result_t result = {0};
   if (!message || !message->payload || message->length != sizeof(rr_sercom_vrig_bind_t)) {
      return;
   }
   const rr_sercom_vrig_bind_t *req = message->payload;
   result.slot = req->slot;
   unsigned pins = req->pins ? req->pins : RR_SERCOM_VRIG_BOTH;
   if (req->slot >= RR_SERCOM_VRIG_MAX || (pins & ~RR_SERCOM_VRIG_BOTH) || !memchr(req->profile, 0, sizeof(req->profile)) ||
       !memchr(req->rig, 0, sizeof(req->rig))) {
      g_strlcpy(result.detail, "Invalid virtual rig request", sizeof(result.detail));
      goto reply;
   }
   bool disconnect = !req->profile[0] && !req->rig[0];
   if (!disconnect && (vrig_removed(req->slot) || !req->profile[0] || !vrig_valid(req->rig) || !rrclient_connection_find(req->profile))) {
      g_strlcpy(result.detail, "Invalid virtual rig or server profile", sizeof(result.detail));
      goto reply;
   }
   char *profiles[2] = {NULL, NULL}, *rigs[2] = {NULL, NULL};
   char names[2][32], services[2][80];
   bool owned[2] = {false, false}, changed[2] = {false, false};
   for (unsigned j = 0; j < 2; j++) {
      if (!(pins & (1u << j))) {
         continue;
      }
      profiles[j] = vrig_setting(req->slot, j, "profile");
      rigs[j] = vrig_setting(req->slot, j, "rig");
      owned[j] = profiles[j] && *profiles[j] && vrig_valid(rigs[j]);
      g_snprintf(names[j], sizeof(names[j]), "tty%s%u", j ? "GPS" : "CAT", req->slot);
      char expected[80];
      g_snprintf(expected, sizeof(expected), "%s.%s", owned[j] ? rigs[j] : "", j ? "gps-out" : "cat");
      serial_binding_t *b = binding(names[j]);
      const bool unbound = b && !strcmp(b->profile, "vrig-unbound") &&
                           !strcmp(b->service, j ? "vrig.gps-out" : "rig.cat");
      if (b && !unbound && (!owned[j] || strcmp(b->service, expected) || strcmp(b->profile, profiles[j]))) {
         g_snprintf(result.detail, sizeof(result.detail), "%s is manually configured; detach it first", names[j]);
         goto done;
      }
      g_snprintf(services[j], sizeof(services[j]), "%s.%s", req->rig, j ? "gps-out" : "cat");
   }
   for (unsigned j = 0; j < 2; j++) {
      if (!(pins & (1u << j))) {
         continue;
      }
      serial_binding_t *b = binding(names[j]);
      if (!disconnect && b && !strcmp(b->service, services[j]) && !strcmp(b->profile, req->profile)) {
         continue;
      }
      changed[j] = true;
      if (b) {
         /* Never tear down a live PTY merely because the user repatches
          * CAT/GPS. External programs retain the same open slave fd. */
         g_strlcpy(b->service, disconnect ? (j ? "vrig.gps-out" : "rig.cat")
                                          : services[j], sizeof(b->service));
         g_strlcpy(b->profile, disconnect ? "vrig-unbound" : req->profile,
                   sizeof(b->profile));
         b->radio[0] = '\0';
         b->focus_room[0] = '\0';
         if (!disconnect)
            (void)service_radio(b->service, b->radio, sizeof(b->radio));
         continue;
      }
      if (disconnect) continue;
      char full[96];
      g_snprintf(full, sizeof(full), "%s@%u", services[j], j ? 4800 : 38400);
      if (!serial_attach(names[j], full, NULL, req->profile)) {
         g_snprintf(result.detail, sizeof(result.detail), "Could not attach %s (PTY/config error)", names[j]);
         goto rollback;
      }
   }
   for (unsigned j = 0; j < 2; j++) {
      if (!(pins & (1u << j))) {
         continue;
      }
      char key[64], full[96];
      g_snprintf(key, sizeof(key), "serial.%s", names[j]);
      if (disconnect) {
         dict_del(cfg, key);
      } else {
         g_snprintf(full, sizeof(full), "%s@%u", services[j], j ? 4800 : 38400);
         dict_add(cfg, key, full);
      }
      vrig_save(req->slot, j, "profile", req->profile);
      vrig_save(req->slot, j, "rig", req->rig);
   }
   /* Keep the legacy manager's combined keys meaningful only for a combined request.
    * Independent overrides remain authoritative even when legacy keys are present. */
   if (pins == RR_SERCOM_VRIG_BOTH) {
      char key[64];
      g_snprintf(key, sizeof(key), "serial.vrig.%u.profile", req->slot);
      rrclient_database_setting_set(key, req->profile);
      g_snprintf(key, sizeof(key), "serial.vrig.%u.rig", req->slot);
      rrclient_database_setting_set(key, req->rig);
   }
   gps_outputs_changed();
   /* A disconnected pin remains a usable local PTY but fails closed. */
   if (disconnect && !rr_sercom_vrig_ensure_ports(req->slot)) {
      g_strlcpy(result.detail, "Binding removed, but virtual PTY could not be restored", sizeof(result.detail));
      goto done;
   }
   result.success = true;
   g_snprintf(result.detail, sizeof(result.detail), "vrig%u %s %s", req->slot,
              pins == RR_SERCOM_VRIG_BOTH  ? "CAT/GPS"
              : pins == RR_SERCOM_VRIG_CAT ? "CAT"
                                           : "GPS",
              disconnect ? "disconnected" : "bound");
   goto done;
rollback:
   for (unsigned j = 0; j < 2; j++) {
      if (!changed[j]) continue;
      serial_binding_t *b = binding(names[j]);
      if (!b) continue;
      /* Restore the previous routing in place. Closing a PTY here would
       * invalidate an external application's open CAT/GPS descriptor. */
      if (owned[j]) {
         g_snprintf(b->service, sizeof(b->service), "%s.%s",
                    rigs[j], j ? "gps-out" : "cat");
         g_strlcpy(b->profile, profiles[j], sizeof(b->profile));
      } else {
         g_strlcpy(b->service, j ? "vrig.gps-out" : "rig.cat", sizeof(b->service));
         g_strlcpy(b->profile, "vrig-unbound", sizeof(b->profile));
      }
      b->radio[0] = '\0';
      b->focus_room[0] = '\0';
      if (owned[j]) (void)service_radio(b->service, b->radio, sizeof(b->radio));
   }
   (void)rr_sercom_vrig_ensure_ports(req->slot);
   gps_outputs_changed();
done:
   for (unsigned j = 0; j < 2; j++) {
      g_free(profiles[j]);
      g_free(rigs[j]);
   }
reply:;
   rr_event_message_t response = {.name = RR_SERCOM_VRIG_BIND_RESULT, .payload = &result, .length = sizeof(result)};
   event_emit_message(&response);
}

static bool serial_wire_apply(const rr_sercom_serial_wire_t *wire, bool persist) {
   if (wire->vrig >= RR_SERCOM_VRIG_MAX || wire->modem > RR_LOCAL_MODEM_MAX || (wire->modem && vrig_removed(wire->vrig))) {
      return false;
   }
   unsigned *edge = wire->to_modem ? &vrig_modem_tx[wire->vrig] : &vrig_modem_rx[wire->vrig];
   /* A modem input has one producer. Output may fan out to listeners. */
   if (wire->to_modem && wire->modem) {
      for (unsigned i = 0; i < RR_SERCOM_VRIG_MAX; i++) {
         if (i != wire->vrig && vrig_modem_tx[i] == wire->modem) {
            return false;
         }
      }
   }
   char name[32], key[80], value[16];
   g_snprintf(name, sizeof(name), "ttyMODEM%u", wire->vrig);
   bool created = false;
   if (wire->modem && !binding(name)) {
      /* No remote profile is used by this local byte endpoint. */
      if (!serial_attach(name, "vrig.modem", NULL, "local-graph")) {
         return false;
      }
      created = true;
   }
   if (persist) {
      g_snprintf(key, sizeof(key), "serial.vrig.%u.modem.%s", wire->vrig, wire->to_modem ? "tx" : "rx");
      g_snprintf(value, sizeof(value), "%u", wire->modem);
      if (!rrclient_database_setting_set(key, value)) {
         if (created) {
            serial_disconnect(name);
         }
         return false;
      }
   }
   *edge = wire->modem;
   if (!vrig_modem_tx[wire->vrig] && !vrig_modem_rx[wire->vrig] && binding(name)) {
      serial_disconnect(name);
   }
   return true;
}

bool rr_sercom_vrig_remove(unsigned slot) {
   if (slot >= RR_SERCOM_VRIG_MAX) {
      return false;
   }
   bool ok = true;
   for (unsigned j = 0; j < 2; j++) {
      char name[32], key[96];
      g_snprintf(name, sizeof(name), "tty%s%u", j ? "GPS" : "CAT", slot);
      if (binding(name)) {
         serial_disconnect(name);
      }
      g_snprintf(key, sizeof(key), "serial.%s", name);
      dict_del(cfg, key);
      for (unsigned field = 0; field < 2; field++) {
         g_snprintf(key, sizeof(key), "serial.vrig.%u.%s.%s", slot, j ? "gps" : "cat", field ? "rig" : "profile");
         if (!rrclient_database_setting_set(key, "")) {
            ok = false;
         }
      }
      if (!serial_wire_apply(&(rr_sercom_serial_wire_t){.vrig = slot, .to_modem = j == 0}, true)) {
         ok = false;
      }
   }
   char key[80];
   g_snprintf(key, sizeof(key), "serial.vrig.%u.profile", slot);
   if (!rrclient_database_setting_set(key, "")) {
      ok = false;
   }
   g_snprintf(key, sizeof(key), "serial.vrig.%u.rig", slot);
   if (!rrclient_database_setting_set(key, "")) {
      ok = false;
   }
   return ok;
}
static void serial_wire_request(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(rr_sercom_serial_wire_t)) {
      return;
   }
   const rr_sercom_serial_wire_t *wire = message->payload;
   rr_sercom_serial_wire_result_t result = {.wire = *wire, .success = serial_wire_apply(wire, true)};
   rr_event_message_t reply = {.name = RR_SERCOM_SERIAL_WIRE_RESULT, .payload = &result, .length = sizeof(result)};
   event_emit_message(&reply);
}

static void serial_modem_output(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(rr_sercom_serial_bytes_t)) {
      return;
   }
   const rr_sercom_serial_bytes_t *packet = message->payload;
   if (!packet->modem || packet->modem > RR_LOCAL_MODEM_MAX || !packet->length || packet->length > sizeof(packet->bytes)) {
      return;
   }
   for (unsigned i = 0; i < RR_SERCOM_VRIG_MAX; i++) {
      if (vrig_modem_rx[i] != packet->modem) {
         continue;
      }
      char name[32];
      g_snprintf(name, sizeof(name), "ttyMODEM%u", i);
      serial_binding_t *b = binding(name);
      if (b && rr_serial_write(b->port, (const char *)packet->bytes, packet->length)) {
         console_notify(b->name, (const char *)packet->bytes, packet->length, true);
      } else {
         Log(LOG_WARN, "serial", "%s: modem serial output dropped (unavailable or full)", name);
      }
   }
}

static bool serial_wire_restore(void) {
   bool ok = true;
   for (unsigned i = 0; i < RR_SERCOM_VRIG_MAX; i++) {
      if (vrig_removed(i)) {
         continue;
      }
      for (unsigned direction = 0; direction < 2; direction++) {
         char key[80];
         g_snprintf(key, sizeof(key), "serial.vrig.%u.modem.%s", i, direction ? "tx" : "rx");
         char *value = rrclient_database_setting_get(key);
         if (value && *value) {
            char *end = NULL;
            unsigned long modem = strtoul(value, &end, 10);
            if (*end || modem > RR_LOCAL_MODEM_MAX ||
                !serial_wire_apply(&(rr_sercom_serial_wire_t){.vrig = i, .modem = (unsigned)modem, .to_modem = direction != 0}, false)) {
               ok = false;
            }
         }
         g_free(value);
      }
   }
   return ok;
}

void rr_sercom_shutdown(void) {
   if (serial_wire_token) {
      event_off_token(serial_wire_token);
      serial_wire_token = NULL;
   }
   if (serial_modem_output_token) {
      event_off_token(serial_modem_output_token);
      serial_modem_output_token = NULL;
   }
   memset(vrig_modem_tx, 0, sizeof(vrig_modem_tx));
   memset(vrig_modem_rx, 0, sizeof(vrig_modem_rx));
   if (remote_modem_token) {
      event_off_token(remote_modem_token);
   }

   if (vrig_bind_token) {
      event_off_token(vrig_bind_token);
   }
   vrig_bind_token = NULL;
   remote_modem_token = NULL;
   while (console_observers) {
      rr_sercom_unobserve(console_observers);
   }
   while (bindings) {
      serial_disconnect(bindings->name);
   }

   if (host_timer) {
      g_source_destroy(host_timer);
      g_source_unref(host_timer);
      host_timer = NULL;
   }

   if (gps_invalid_timer) {
      g_source_destroy(gps_invalid_timer);
      g_source_unref(gps_invalid_timer);
      gps_invalid_timer = NULL;
   }
   event_off_token(serial_message_token);
   event_off_token(serial_binary_token);
   if (modem_message_token) {
      event_off_token(modem_message_token);
   }
   modem_message_token = NULL;
   for (unsigned i = 0; i < RR_REMOTE_MODEM_SLOTS; i++) {
      if (remote_modems[i].connection) {
         remote_modem_reset_slot(i);
      }
      memset(&remote_modems[i], 0, sizeof(remote_modems[i]));
   }
   event_off_token(authorized_token);
   event_off_token(disconnected_token);
   event_off_token(auth_error_token);
   event_off_token(http_error_token);
   serial_message_token = serial_binary_token = authorized_token = disconnected_token = auth_error_token = http_error_token = NULL;

   if (gps_output_token) {
      event_off_token(gps_output_token);
      gps_output_token = NULL;
   }

   if (pty_directory_lock >= 0) {
      close(pty_directory_lock);
      pty_directory_lock = -1;
   }
}

static void serial_attach_in_context(void *arg) {
   dict *request = arg;
   bool ok = rr_sercom_attach(dict_get(request, "name", ""), dict_get(request, "service", ""), NULL);
   dict_add(request, "success", ok ? "true" : "false");
}

static void serial_attach_event(const char *event, const char *payload, rrconn_t *unused_connection, void *unused) {
   (void)event;
   (void)unused_connection;
   (void)unused;
   dict *request = payload ? json2dict(payload) : NULL;

   if (!request) {
      return;
   }
   rrconn_t *conn = rrclient_connection_find(dict_get(request, "profile", ""));

   if (conn && conn->authenticated && conn->is_ws) {
      rrclient_connection_dispatch(conn, serial_attach_in_context, request);
   }
   dict *reply = dict_new();
   dict_add(reply, "id", dict_get(request, "id", ""));
   dict_add(reply, "success", dict_get(request, "success", "false"));
   char *json = dict2json(reply);

   if (json) {
      event_emit("client.serial.attach-result", NULL, json);
      free(json);
   }
   dict_free(reply);
   dict_free(request);
}

bool rr_sercom_init(void) {
   if (!remote_modem_token) {
      remote_modem_token = event_on_message_domain_token(RR_SERCOM_MODEM_REQUEST, remote_modem_request, NULL, "core");
   }
   event_on_domain_token("client.serial.attach-request", serial_attach_event, NULL, "core");

   if (!vrig_bind_token) {
      vrig_bind_token = event_on_message_domain_token(RR_SERCOM_VRIG_BIND_REQUEST, vrig_bind_request, NULL, "core");
   }

   /* Must precede opening any PTYs, including configured ones. */
   if (!serial_pty_startup_cleanup()) {
      return false;
   }

   if (!gps_output_token) {
      gps_output_token = event_on_token("serial.gps.output", gps_output, NULL);
   }

   if (!serial_message_token) {
      serial_message_token = event_on_token("ws.msg.serial", host_message, NULL);
   }
   if (!modem_message_token) {
      modem_message_token = event_on_token("ws.msg.modem", remote_modem_message, NULL);
   }

   if (!serial_binary_token) {
      serial_binary_token = event_on_binary_token(RR_SERIAL_FRAME_EVENT, host_frame, NULL);
   }

   if (!authorized_token) {
      authorized_token = event_on_token("authorized", host_connection, NULL);
   }

   if (!disconnected_token) {
      disconnected_token = event_on_token("disconnected", host_connection, NULL);
   }

   if (!http_error_token) {
      http_error_token = event_on_token("http.error", host_connection, NULL);
   }

   if (!auth_error_token) {
      auth_error_token = event_on_token("auth.error", host_connection, NULL);
   }

   if (!host_timer) {
      host_timer = g_timeout_source_new(20);
      g_source_set_callback(host_timer, host_tick, NULL, NULL);
      g_source_attach(host_timer, rrclient_core_context());
   }

   if (!gps_invalid_timer) {
      gps_invalid_timer = g_timeout_source_new_seconds(1);
      g_source_set_callback(gps_invalid_timer, gps_invalid_tick, NULL, NULL);
      g_source_attach(gps_invalid_timer, rrclient_core_context());
   }
   bool ok = true;
   // [serial] is an extensible name -> service map. Defaults are read separately.
   const char *key;
   char *value;
   int rank = 0;
   while (cfg && (rank = dict_enumerate(cfg, rank, &key, &value)) >= 0) {
      if (!key || strncmp(key, "serial.", 7)) {
         continue;
      }
      const char *name = key + 7;

      if (vrig_reserved_name(name)) {
         if (value && *value && strcmp(value, "none")) {
            Log(LOG_WARN, "serial", "Ignoring direct mapping for %s; use virtual rig routing", name);
         }
         continue;
      }
      const char *service = cfg_get(key);

      if (service && *service && strcmp(service, "none") && !binding(name)) {
         if (!rr_sercom_attach(name, service, NULL)) {
            ok = false;
         }
      }
   }
   if (!serial_wire_token) {
      serial_wire_token = event_on_message_domain_token(RR_SERCOM_SERIAL_WIRE_REQUEST, serial_wire_request, NULL, "core");
   }
   if (!serial_modem_output_token) {
      serial_modem_output_token = event_on_message_domain_token(RR_SERCOM_SERIAL_MODEM_OUTPUT, serial_modem_output, NULL, "core");
   }
   if (!vrig_restore() || !serial_wire_restore()) {
      ok = false;
   }

   /* Built-in floating PTYs are permanent. Explicit service mappings win, but "none" must not remove one of these reserved endpoints. */
   if (!binding("ttyCAT")) {
      if (!rr_sercom_attach("ttyCAT", "rig.cat", NULL)) {
         ok = false;
      }
   }

   if (!binding("ttyGPS")) {
      if (!rr_sercom_attach("ttyGPS", "rig.gps-out@4800", NULL)) {
         ok = false;
      }
   }

   if (!binding("ttyMODEM")) {
      if (!rr_sercom_attach("ttyMODEM", "rig.modem", NULL)) {
         ok = false;
      }
   }

   /* GTK can select the initial rig tab before the serial bindings exist. Synchronize the floating port with that tab on initialization, not only on later
    * notebook switch-page signals. */
   const char *selected_server = rrclient_selected_server();
   const char *selected_room = rrclient_media_active_room();

   if (selected_server && *selected_server && selected_room && *selected_room) {
      rr_sercom_focus_room(selected_server, selected_room);
   }

   return ok;
}

static void list_port(rr_serial_t *port, void *user) {
   const char *service = rr_sercom_binding(rr_serial_name(port));
   ui_print(NULL, "%s: %s -> %s", rr_serial_name(port), rr_serial_path(port), service ? service : "unbound");
}

bool cmd_sercom(int argc, char **args) {
   bool list = argc == 1 || (argc == 2 && !strcasecmp(args[1], "list"));
   bool remote = argc == 2 && !strcasecmp(args[1], "remote");

   if (list || remote) {
      if (list) {
         ui_print(NULL, "Local serial attachments:");

         if (!bindings) {
            ui_print(NULL, "No serial endpoints attached");
         }
         rr_serial_foreach(list_port, NULL);
      }

      rrconn_t *selected = rrclient_active_connection();

      if (!selected) {
         ui_print(NULL, "Not connected; server serial ports unavailable");

         return remote;
      }
      dict *d = dict_new();

      if (!d) {
         return true;
      }
      ui_print(NULL, "Available server serial ports:");
      dict_add(d, "msg.type", "serial");
      dict_add(d, "serial.cmd", "list");
      bool sent = ws_send_dict(NULL, selected, d, WEBSOCKET_OP_TEXT);
      dict_free(d);

      return !sent;
   }

   if (argc == 5 && !strcasecmp(args[1], "wire")) {
      char *end_slot = NULL, *end_modem = NULL;
      unsigned long slot = strtoul(args[2], &end_slot, 10);
      unsigned long modem = strtoul(args[4], &end_modem, 10);
      bool tx = !strcmp(args[3], "tx");
      if (!*args[2] || !*args[4] || *end_slot || *end_modem || slot >= RR_SERCOM_VRIG_MAX || modem > RR_LOCAL_MODEM_MAX || (!tx && strcmp(args[3], "rx"))) {
         return true;
      }
      rr_sercom_serial_wire_t wire = {.vrig = (unsigned)slot, .modem = (unsigned)modem, .to_modem = tx};
      event_emit_message(&(rr_event_message_t){.name = RR_SERCOM_SERIAL_WIRE_REQUEST, .payload = &wire, .length = sizeof(wire)});
      return false;
   }

   if (argc == 3 && !strcasecmp(args[1], "modem")) {
      bool ok = rr_sercom_select_modem(args[2]);
      ui_print(NULL, "ttyMODEM: %s", ok ? "selected" : "invalid modem port or no active rig");

      return !ok;
   }

   if ((argc == 4 || argc == 5) && !strcasecmp(args[1], "attach")) {
      bool ok = rr_sercom_attach(args[2], args[3], argc == 5 ? args[4] : NULL);
      ui_print(NULL, "%s: %s", args[2], ok ? "attached" : "attach failed (disconnect an existing binding first)");

      return !ok;
   }

   if (argc == 3 && !strcasecmp(args[1], "disconnect")) {
      bool ok = rr_sercom_disconnect(args[2]);
      ui_print(NULL, "%s: %s", args[2], ok ? "disconnected" : "not attached");

      return !ok;
   }
   ui_print(NULL,
            "Usage: /sercom [list | remote | wire <vrig> <tx|rx> <modem-or-0> | modem ttyMODEMN | attach <name> "
            "<rigN.cat|rig.gps-out|rigN.gps-in/out|station.gps-in/out|rig.nmea-out|rigN.nmea-out|station.nmea-out|host:port[@baud,mode]> [device] | disconnect "
            "<name>]");

   return true;
}
