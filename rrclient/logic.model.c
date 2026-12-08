/* SPDX-License-Identifier: GPL-2.0-only */
/* Shared client graph topology and persistence; never keys a transmitter. */
#include <stdint.h>
#include <rrclient/logic.model.h>
#include <librustyaxe/event-bus.h>
#include <librustyaxe/json.h>
#include <librustyui/action.h>
#include <rrscript/host.h>
#include <rrclient/audio.h>
#include <rrclient/audio.blocks.h>
#include <rrclient/local.modem.h>
#include <rrclient/sercom.h>
#include <rrclient/database.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#define LOGIC_STORE "audio.graph.control.v2"
gate_view_t rr_logic_blocks[MAX_UI_GATES];
wire_view_t rr_logic_wires[MAX_UI_WIRES];
unsigned rr_logic_block_count, rr_logic_wire_count;
static unsigned rr_logic_serial;
rr_control_graph_t *rr_logic_model;
static rr_pages_t *logic_pages;
/* Last completed model edit, independent of database availability. */
static gchar *logic_committed_snapshot;
static rrui_actions_t *logic_actions;
static GThread *logic_actions_owner;
#define LOGIC_LAYOUT_ACTION "routing.logic.layout.set"
#define LOGIC_LAYOUT_SIGNATURE "(a(sdddd))"

gate_view_t *rr_logic_find(const char *id) {
   if (!id) {
      return NULL;
   }
   for (unsigned i = 0; i < rr_logic_block_count; i++) {
      if (!strcmp(rr_logic_blocks[i].id, id)) {
         return &rr_logic_blocks[i];
      }
   }
   return NULL;
}

/* Timer blocks are ordinary boolean graph sources. Their scheduling uses
 * the same RustyScript GLib scheduler as timer.after/every. Runtime state
 * is never serialized as a hardware/control permission. */
static void (*timer_notify)(void *);
static void *timer_notify_user;
void rr_logic_timer_set_notify(void (*notify)(void *), void *user) {
   timer_notify = notify;
   timer_notify_user = user;
}
static void logic_timer_signal(const char *id, bool level) {
   if (rr_logic_model) {
      rr_control_graph_source_set(rr_logic_model, id, true, level);
   }
   if (timer_notify) {
      timer_notify(timer_notify_user);
   }
}
static gboolean logic_timer_pulse_end(gpointer user) {
   const char *id = user;
   gate_view_t *block = rr_logic_find(id);
   if (block && block->timer) {
      block->timer_pulse_source = 0;
      logic_timer_signal(id, false);
   }
   return G_SOURCE_REMOVE;
}
static void logic_timer_emit(gate_view_t *block) {
   logic_timer_signal(block->id, true);
   if (block->timer_pulse_source) {
      g_source_remove(block->timer_pulse_source);
   }
   block->timer_pulse_source = rrscript_timer_schedule(100, FALSE, logic_timer_pulse_end, g_strdup(block->id), g_free);
   if (!block->timer_pulse_source) {
      logic_timer_signal(block->id, false);
   }
}
/* OUT is a maintained dusk-to-dawn state. DUSK and DAWN are
 * individual one-shot event pins, held for one scheduler tick (1 second).
 * On startup/reconfigure, compute state but do not replay old pulses. */
static void logic_solar_sources(const char *id, bool add) {
   char pin[RR_CONTROL_NAME_LEN];
   g_snprintf(pin, sizeof(pin), "%s.dusk", id);
   if (add) {
      rr_control_graph_source_add(rr_logic_model, pin);
   } else {
      rr_control_graph_source_remove(rr_logic_model, pin);
   }
   g_snprintf(pin, sizeof(pin), "%s.dawn", id);
   if (add) {
      rr_control_graph_source_add(rr_logic_model, pin);
   } else {
      rr_control_graph_source_remove(rr_logic_model, pin);
   }
}
static void logic_pin_parent(const char *source, char result[RR_CONTROL_NAME_LEN]) {
   g_strlcpy(result, source ? source : "", RR_CONTROL_NAME_LEN);
   char *suffix = strrchr(result, '.');
   if (suffix && (!strcmp(suffix, ".dusk") || !strcmp(suffix, ".dawn"))) {
      *suffix = 0;
   }
}
static gboolean logic_solar_latest(const gate_view_t *b, gint64 now, gint64 latest[2]) {
   if (!b || !b->timer_location_set) {
      return FALSE;
   }
   gint64 midnight = now - now % 86400;
   if (now < 0 && now % 86400) {
      midnight -= 86400;
   }
   latest[0] = latest[1] = G_MININT64;
   const guint events[2] = {b->timer_on_event, b->timer_off_event};
   const gint offsets[2] = {b->timer_on_offset_seconds, b->timer_off_offset_seconds};
   for (guint edge = 0; edge < 2; edge++) {
      if (events[edge] > 3) {
         return FALSE;
      }
      for (gint day = -3; day <= 1; day++) {
         gint64 timestamp = 0;
         if (!rrscript_timer_solar_altitude_utc(midnight + (gint64)day * 86400, b->timer_latitude, b->timer_longitude, (events[edge] & 1u) != 0,
                                                events[edge] >= 2 ? -3. : -6., &timestamp)) {
            continue;
         }
         timestamp += offsets[edge];
         if (timestamp <= now && timestamp > latest[edge]) {
            latest[edge] = timestamp;
         }
      }
   }
   return latest[0] != G_MININT64 && latest[1] != G_MININT64;
}
static void logic_solar_pair_publish(gate_view_t *b, bool events) {
   gint64 now = g_get_real_time() / G_USEC_PER_SEC;
   gint64 latest[2];
   gboolean known = logic_solar_latest(b, now, latest);
   gboolean dusk = known && latest[0] > latest[1];
   gint64 previous = b->timer_last_observed_unix;
   char name[RR_CONTROL_NAME_LEN];
   rr_control_graph_source_set(rr_logic_model, b->id, known, known && dusk);
   g_snprintf(name, sizeof(name), "%s.dusk", b->id);
   gboolean fire_dusk = events && known && latest[0] > previous && latest[0] <= now;
   rr_control_graph_source_set(rr_logic_model, name, known, fire_dusk);
   g_snprintf(name, sizeof(name), "%s.dawn", b->id);
   gboolean fire_dawn = events && known && latest[1] > previous && latest[1] <= now;
   rr_control_graph_source_set(rr_logic_model, name, known, fire_dawn);
   b->timer_last_observed_unix = now;
   b->timer_solar_level = dusk;
   if (timer_notify) {
      timer_notify(timer_notify_user);
   }
}
static gboolean logic_timer_tick(gpointer user) {
   const char *id = user;
   gate_view_t *block = rr_logic_find(id);
   if (!block || !block->timer) {
      return G_SOURCE_REMOVE;
   }
   if (block->timer_mode == 0) {
      block->timer_source = 0;
      logic_timer_signal(id, false);
      return G_SOURCE_REMOVE;
   }
   if (block->timer_mode == 1) {
      block->timer_source = 0;
      logic_timer_emit(block);
      return G_SOURCE_REMOVE;
   }
   if (block->timer_mode == 2) {
      logic_timer_emit(block);
      return G_SOURCE_CONTINUE;
   }
   if (block->timer_mode >= 4 && block->timer_mode <= 6) {
      logic_solar_pair_publish(block, true);
      return G_SOURCE_CONTINUE;
   }
   GDateTime *now = g_date_time_new_now_local();
   if (!now) {
      return G_SOURCE_CONTINUE;
   }
   gint64 day = (gint64)g_date_time_get_year(now) * 400 + g_date_time_get_day_of_year(now);
   guint seconds = (guint)g_date_time_get_hour(now) * 3600u + (guint)g_date_time_get_minute(now) * 60u + (guint)g_date_time_get_second(now);
   if (day != block->timer_last_day && seconds >= block->timer_seconds_of_day) {
      block->timer_last_day = day;
      logic_timer_emit(block);
   }
   g_date_time_unref(now);
   return G_SOURCE_CONTINUE;
}
static void logic_timer_cancel_sources(gate_view_t *block) {
   if (block->timer_source) {
      g_source_remove(block->timer_source);
      block->timer_source = 0;
   }
   if (block->timer_pulse_source) {
      g_source_remove(block->timer_pulse_source);
      block->timer_pulse_source = 0;
   }
}
gboolean rr_logic_timer_stop(const char *id) {
   gate_view_t *b = rr_logic_find(id);
   if (!b || !b->timer) {
      return FALSE;
   }
   logic_timer_cancel_sources(b);
   logic_timer_signal(b->id, false);
   if (b->timer_mode >= 4 && b->timer_mode <= 6) {
      char pin[RR_CONTROL_NAME_LEN];
      g_snprintf(pin, sizeof(pin), "%s.dusk", id);
      rr_control_graph_source_set(rr_logic_model, pin, true, false);
      g_snprintf(pin, sizeof(pin), "%s.dawn", id);
      rr_control_graph_source_set(rr_logic_model, pin, true, false);
   }
   return TRUE;
}
gboolean rr_logic_timer_start(const char *id) {
   gate_view_t *b = rr_logic_find(id);
   if (!b || !b->timer) {
      return FALSE;
   }
   rr_logic_timer_stop(id);
   b->timer_last_observed_unix = g_get_real_time() / G_USEC_PER_SEC;
   if (b->timer_mode >= 4 && b->timer_mode <= 6) {
      logic_solar_pair_publish(b, false);
   }
   if (b->timer_mode == 0) {
      logic_timer_signal(id, true);
   }
   if (b->timer_mode == 3) {
      GDateTime *now = g_date_time_new_now_local();
      if (!now) {
         return FALSE;
      }
      gint64 today = (gint64)g_date_time_get_year(now) * 400 + g_date_time_get_day_of_year(now);
      guint seconds = (guint)g_date_time_get_hour(now) * 3600u + (guint)g_date_time_get_minute(now) * 60u + (guint)g_date_time_get_second(now);
      b->timer_last_day = seconds < b->timer_seconds_of_day ? today - 1 : today;
      g_date_time_unref(now);
   }
   b->timer_last_solar_event = G_MININT64;
   b->timer_last_observed_unix = g_get_real_time() / G_USEC_PER_SEC;
   b->timer_source = rrscript_timer_schedule(b->timer_mode >= 3 ? 1000u : b->timer_ms, b->timer_mode >= 2, logic_timer_tick, g_strdup(id), g_free);
   if (!b->timer_source) {
      logic_timer_signal(id, false);
      return FALSE;
   }
   return TRUE;
}
gboolean rr_logic_timer_configure(const char *id, unsigned mode, guint milliseconds, unsigned seconds_of_day) {
   gate_view_t *b = rr_logic_find(id);
   if (!b || !b->timer || mode > 6 || seconds_of_day >= 86400u || ((mode < 3) && (milliseconds < 100u || milliseconds > 1209600000u))) {
      return FALSE;
   }
   gboolean was_solar = b->timer_mode >= 4 && b->timer_mode <= 6;
   gboolean now_solar = mode >= 4 && mode <= 6;
   rr_logic_timer_stop(id);
   if (was_solar && !now_solar) {
      /* Remove cables before removing their dynamic source pins. */
      for (unsigned i = 0; i < rr_logic_wire_count;) {
         char parent[RR_CONTROL_NAME_LEN];
         logic_pin_parent(rr_logic_wires[i].from, parent);
         if (!strcmp(parent, id) && strcmp(rr_logic_wires[i].from, id)) {
            rr_logic_disconnect_index(i);
         } else {
            i++;
         }
      }
      logic_solar_sources(id, false);
   } else if (!was_solar && now_solar) {
      logic_solar_sources(id, true);
   }
   b->timer_mode = mode;
   b->timer_ms = milliseconds;
   b->timer_seconds_of_day = seconds_of_day;
   rr_logic_save();
   return rr_logic_timer_start(id);
}
gboolean rr_logic_timer_solar_edge(const char *id, gboolean dawn) {
   gate_view_t *b = rr_logic_find(id);
   if (!b || !b->timer) {
      return FALSE;
   }
   b->timer_solar_dawn = dawn;
   rr_logic_save();
   return TRUE;
}
gboolean rr_logic_timer_solar_pair(const char *id, unsigned on_event, gint on_offset_seconds, unsigned off_event, gint off_offset_seconds) {
   gate_view_t *b = rr_logic_find(id);
   if (!b || !b->timer || on_event > 3 || off_event > 3 || on_offset_seconds < -86400 || on_offset_seconds > 86400 || off_offset_seconds < -86400 ||
       off_offset_seconds > 86400) {
      return FALSE;
   }
   b->timer_on_event = on_event;
   b->timer_off_event = off_event;
   b->timer_on_offset_seconds = on_offset_seconds;
   b->timer_off_offset_seconds = off_offset_seconds;
   rr_logic_save();
   return TRUE;
}
gboolean rr_logic_timer_solar_configure(const char *id, gboolean location_set, double latitude, double longitude, gint offset_seconds) {
   gate_view_t *b = rr_logic_find(id);
   if (!b || !b->timer || !isfinite(latitude) || !isfinite(longitude) || latitude < -90. || latitude > 90. || longitude < -180. || longitude > 180. ||
       offset_seconds < -86400 || offset_seconds > 86400) {
      return FALSE;
   }
   b->timer_location_set = location_set;
   b->timer_latitude = latitude;
   b->timer_longitude = longitude;
   b->timer_offset_seconds = offset_seconds;
   rr_logic_save();
   return TRUE;
}
gate_view_t *rr_logic_add_timer(unsigned mode, guint milliseconds, unsigned seconds_of_day) {
   rr_logic_model_init();
   if (!rr_logic_model || rr_logic_block_count >= MAX_UI_GATES || mode > 6 || seconds_of_day >= 86400u ||
       (mode < 3 && (milliseconds < 100u || milliseconds > 1209600000u))) {
      return NULL;
   }
   char id[RR_CONTROL_NAME_LEN];
   do {
      g_snprintf(id, sizeof(id), "timer.%u", ++rr_logic_serial);
   } while (rr_logic_find(id));
   if (!rr_control_graph_source_add(rr_logic_model, id)) {
      return NULL;
   }
   if (mode >= 4) {
      logic_solar_sources(id, true);
   }
   logic_timer_signal(id, false);
   gate_view_t *b = &rr_logic_blocks[rr_logic_block_count++];
   *b = (gate_view_t){.constant = TRUE,
                      .timer = TRUE,
                      .timer_mode = mode,
                      .timer_on_event = 0,
                      .timer_off_event = 1,
                      .timer_ms = milliseconds,
                      .timer_seconds_of_day = seconds_of_day,
                      .x = 100. + (rr_logic_block_count % 3) * 240.,
                      .y = 600. + (rr_logic_block_count / 3) * 165.};
   g_strlcpy(b->id, id, sizeof(b->id));
   rr_logic_save();
   rr_logic_timer_start(id);
   return b;
}
static gchar *logic_serialize(void) {
   GKeyFile *k = g_key_file_new();
   g_key_file_set_integer(k, "control", "version", 2);
   g_key_file_set_integer(k, "control", "gates", (int)rr_logic_block_count);
   g_key_file_set_integer(k, "control", "wires", (int)rr_logic_wire_count);
   g_key_file_set_integer(k, "control", "serial", (int)rr_logic_serial);
   if (logic_pages) {
      char *layout = rr_pages_export(logic_pages);
      if (layout) {
         g_key_file_set_string(k, "control", "page-layout", layout);
         g_free(layout);
      }
   }
   for (unsigned i = 0; i < rr_logic_block_count; i++) {
      char group[40], x[G_ASCII_DTOSTR_BUF_SIZE], y[G_ASCII_DTOSTR_BUF_SIZE];
      g_snprintf(group, sizeof(group), "gate.%u", i);
      g_key_file_set_string(k, group, "id", rr_logic_blocks[i].id);
      g_key_file_set_string(k, group, "kind",
                            rr_logic_blocks[i].sign       ? "SIGN"
                            : rr_logic_blocks[i].timer    ? "TIMER"
                            : rr_logic_blocks[i].constant ? (rr_logic_blocks[i].level ? "TRUE" : "FALSE")
                                                          : rr_gate_kind_name(rr_logic_blocks[i].kind));
      g_key_file_set_integer(k, group, "inputs", (int)rr_logic_blocks[i].inputs);
      if (rr_logic_blocks[i].timer) {
         g_key_file_set_integer(k, group, "timer_mode", (int)rr_logic_blocks[i].timer_mode);
         g_key_file_set_boolean(k, group, "timer_solar_dawn", rr_logic_blocks[i].timer_solar_dawn);
         g_key_file_set_integer(k, group, "timer_on_event", (gint)rr_logic_blocks[i].timer_on_event);
         g_key_file_set_integer(k, group, "timer_off_event", (gint)rr_logic_blocks[i].timer_off_event);
         g_key_file_set_integer(k, group, "timer_on_offset_seconds", rr_logic_blocks[i].timer_on_offset_seconds);
         g_key_file_set_integer(k, group, "timer_off_offset_seconds", rr_logic_blocks[i].timer_off_offset_seconds);
         g_key_file_set_integer(k, group, "timer_ms", (int)rr_logic_blocks[i].timer_ms);
         g_key_file_set_integer(k, group, "timer_seconds_of_day", (int)rr_logic_blocks[i].timer_seconds_of_day);
         g_key_file_set_boolean(k, group, "timer_location_set", rr_logic_blocks[i].timer_location_set);
         g_key_file_set_double(k, group, "timer_latitude", rr_logic_blocks[i].timer_latitude);
         g_key_file_set_double(k, group, "timer_longitude", rr_logic_blocks[i].timer_longitude);
         g_key_file_set_integer(k, group, "timer_offset_seconds", rr_logic_blocks[i].timer_offset_seconds);
      }
      if (rr_logic_blocks[i].sign) {
         g_key_file_set_boolean(k, group, "note", rr_logic_blocks[i].note);
         if (rr_logic_blocks[i].note) {
            g_key_file_set_double(k, group, "width", rr_logic_blocks[i].width);
            g_key_file_set_double(k, group, "height", rr_logic_blocks[i].height);
         }
         g_key_file_set_string(k, group, "label", rr_logic_blocks[i].label);
         g_key_file_set_string(k, group, "off_label", rr_logic_blocks[i].off_label);
         g_key_file_set_integer(k, group, "color", (int)rr_logic_blocks[i].color);
         g_key_file_set_integer(k, group, "on_fg", (int)rr_logic_blocks[i].on_fg);
         g_key_file_set_integer(k, group, "off_fg", (int)rr_logic_blocks[i].off_fg);
         g_key_file_set_integer(k, group, "off_bg", (int)rr_logic_blocks[i].off_bg);
         g_key_file_set_string(k, group, "font", rr_logic_blocks[i].font);
         g_key_file_set_boolean(k, group, "border", rr_logic_blocks[i].border);
      }
      g_ascii_formatd(x, sizeof(x), "%.2f", rr_logic_blocks[i].x);
      g_ascii_formatd(y, sizeof(y), "%.2f", rr_logic_blocks[i].y);
      g_key_file_set_string(k, group, "x", x);
      g_key_file_set_string(k, group, "y", y);
   }
   for (unsigned i = 0; i < rr_logic_wire_count; i++) {
      char group[40];
      g_snprintf(group, sizeof(group), "wire.%u", i);
      g_key_file_set_string(k, group, "from", rr_logic_wires[i].from);
      g_key_file_set_string(k, group, "to", rr_logic_wires[i].to);
      char in_port[16];
      rr_control_graph_port_name(false, rr_logic_wires[i].pin, in_port, sizeof(in_port));
      g_key_file_set_string(k, group, "from_port", "out_a");
      g_key_file_set_string(k, group, "to_port", in_port);
   }
   gchar *value = g_key_file_to_data(k, NULL, NULL);
   g_key_file_unref(k);
   return value;
}
/* Only presentation geometry is recordable here. Never serialize the
 * rest of the graph into a macro: it can contain private text or live
 * control topology. Keep the batch atomic and use stable node identities. */
typedef struct {
   gate_view_t *block;
   double x, y, w, h;
} logic_geometry_t;

static gboolean logic_geometry_valid(const gate_view_t *b, double x, double y, double w, double h) {
   return b && isfinite(x) && isfinite(y) && x >= 0. && y >= 0. && x <= 100000. && y <= 100000. &&
          (b->note ? (isfinite(w) && isfinite(h) && w >= 120. && w <= 1200. && h >= 90. && h <= 900.) :
                     (w == 0. && h == 0.));
}

static void logic_geometry_set(const logic_geometry_t *g) {
   g->block->x = g->x;
   g->block->y = g->y;
   if (g->block->note) {
      g->block->width = g->w;
      g->block->height = g->h;
   }
}

static gboolean logic_layout_apply(GVariant *args, char **inverse_id, GVariant **inverse_args, GError **error, void *user) {
   (void)user;
   /* The split GTK experiment still has a legacy shared control graph.
    * Recording observations is safe; replaying mutations from core is not. */
   if (g_thread_self() != logic_actions_owner || !rr_logic_model ||
       !g_strcmp0(g_getenv("RRCLIENT_GTK_THREAD_EXPERIMENT"), "1")) {
      return FALSE;
   }
   char *current = logic_serialize();
   gboolean committed = current && !g_strcmp0(current, logic_committed_snapshot);
   g_free(current);
   if (!committed) {
      /* Reject replay during an unfinished drag or other pending edit. */
      return FALSE;
   }
   GVariant *rows = g_variant_get_child_value(args, 0);
   gsize count = g_variant_n_children(rows);
   if (!count || count > MAX_UI_GATES) {
      g_variant_unref(rows);
      return FALSE;
   }
   logic_geometry_t *next = g_new0(logic_geometry_t, count);
   logic_geometry_t *prior = g_new0(logic_geometry_t, count);
   GVariantBuilder before;
   g_variant_builder_init(&before, G_VARIANT_TYPE("a(sdddd)"));
   gboolean ok = TRUE;
   for (gsize i = 0; i < count; i++) {
      const char *id;
      double x, y, w, h;
      g_variant_get_child(rows, i, "(&sdddd)", &id, &x, &y, &w, &h);
      gate_view_t *b = rr_logic_find(id);
      if (!logic_geometry_valid(b, x, y, w, h)) {
         ok = FALSE;
         break;
      }
      for (gsize j = 0; j < i; j++) {
         if (next[j].block == b) {
            ok = FALSE;
         }
      }
      if (!ok) {
         break;
      }
      next[i] = (logic_geometry_t){b, x, y, w, h};
      prior[i] = (logic_geometry_t){b, b->x, b->y, b->note ? b->width : 0., b->note ? b->height : 0.};
      if (!logic_geometry_valid(b, prior[i].x, prior[i].y, prior[i].w, prior[i].h)) {
         ok = FALSE;
         break;
      }
      g_variant_builder_add(&before, "(sdddd)", b->id, prior[i].x, prior[i].y, prior[i].w, prior[i].h);
   }
   if (ok) {
      for (gsize i = 0; i < count; i++) {
         logic_geometry_set(&next[i]);
      }
      char *serialized = logic_serialize();
      if (serialized && rrclient_database_setting_set(LOGIC_STORE, serialized)) {
         g_free(logic_committed_snapshot);
         logic_committed_snapshot = serialized;
         *inverse_id = g_strdup(LOGIC_LAYOUT_ACTION);
         *inverse_args = g_variant_new("(a(sdddd))", &before);
      } else {
         g_free(serialized);
         for (gsize i = 0; i < count; i++) {
            logic_geometry_set(&prior[i]);
         }
         ok = FALSE;
      }
   }
   if (!ok) {
      g_variant_builder_clear(&before);
      g_set_error_literal(error, g_quark_from_static_string("rrclient-action"), 1,
                          "Layout transaction rejected: invalid node, geometry or persistence failure");
   }
   g_free(next);
   g_free(prior);
   g_variant_unref(rows);
   return ok;
}

/* Shared semantic control edits. The evaluator is copied, including live
 * source validity, rather than reconstructed from a persisted document.
 * On the owner context no signal or timer callback can interleave this
 * transaction. No hardware command or transmitter keying is issued here. */
enum {
   LOGIC_CONNECT, LOGIC_DISCONNECT, LOGIC_CREATE, LOGIC_DELETE,
   LOGIC_CONFIGURE, LOGIC_CONSTANT
};
static const char *const logic_edit_ids[] = {
   "routing.logic.wire.connect", "routing.logic.wire.disconnect",
   "routing.logic.block.create", "routing.logic.block.delete",
   "routing.logic.block.configure", "routing.logic.constant.set"
};
static gboolean logic_edit_owned(void) {
   return logic_actions && g_thread_self() == logic_actions_owner;
}
static gboolean logic_edit_invoke(unsigned op, GVariant *args) {
   args = g_variant_ref_sink(args);
   GError *error = NULL;
   gboolean ok = rrui_actions_invoke(logic_actions, logic_edit_ids[op], args, &error);
   g_clear_error(&error);
   g_variant_unref(args);
   return ok;
}
static gboolean logic_wire_remove_raw(unsigned i) {
   if (i >= rr_logic_wire_count) {
      return FALSE;
   }
   wire_view_t w = rr_logic_wires[i];
   gate_view_t *target = rr_logic_find(w.to);
   if (!(target && target->sign) && !rr_control_graph_disconnect(rr_logic_model, w.from, w.to, w.pin)) {
      return FALSE;
   }
   memmove(&rr_logic_wires[i], &rr_logic_wires[i + 1], (rr_logic_wire_count - i - 1) * sizeof(rr_logic_wires[0]));
   rr_logic_wire_count--;
   return TRUE;
}
static gboolean logic_gate_block(const gate_view_t *b) {
   return b && !b->sign && !b->timer;
}
static gboolean logic_wire_attached(const wire_view_t *w, const char *id) {
   char parent[RR_CONTROL_NAME_LEN];
   logic_pin_parent(w->from, parent);
   return !strcmp(parent, id) || !strcmp(w->to, id);
}
static GVariant *logic_block_spec(const gate_view_t *b, gboolean include_wires) {
   GVariantBuilder wires;
   g_variant_builder_init(&wires, G_VARIANT_TYPE("a(ssu)"));
   for (unsigned i = 0; include_wires && i < rr_logic_wire_count; i++) {
      const wire_view_t *w = &rr_logic_wires[i];
      if (logic_wire_attached(w, b->id)) {
         g_variant_builder_add(&wires, "(ssu)", w->from, w->to, w->pin);
      }
   }
   return g_variant_new("(ssuddua(ssu))", b->id,
      b->constant ? (b->level ? "TRUE" : "FALSE") : rr_gate_kind_name(b->kind),
      b->inputs, b->x, b->y, logic_pages ? rr_pages_node(logic_pages, b->id) : 1u, &wires);
}
static gboolean logic_create_raw(GVariant *args) {
   const char *id, *name;
   guint inputs, page;
   double x, y;
   GVariant *wires;
   g_variant_get(args, "(&s&suddu@a(ssu))", &id, &name, &inputs, &x, &y, &page, &wires);
   gboolean constant = !strcmp(name, "TRUE") || !strcmp(name, "FALSE");
   rr_gate_kind_t kind = RR_GATE_AND;
   const char *prefix = constant ? "constant." : "gate.";
   gboolean ok = FALSE;
   if (rr_logic_block_count >= MAX_UI_GATES || rr_logic_find(id) ||
       !g_str_has_prefix(id, prefix) || strlen(id) >= RR_CONTROL_NAME_LEN ||
       !isfinite(x) || !isfinite(y) || x < 0. || y < 0. || x > 100000. || y > 100000. ||
       !logic_pages || !page || (constant ? inputs != 0 : !rr_gate_kind_parse(name, &kind)) ||
       g_variant_n_children(wires) > MAX_UI_WIRES) {
      goto done;
   }
   const char *digits = id + strlen(prefix);
   char *end = NULL;
   guint64 serial = g_ascii_strtoull(digits, &end, 10);
   char canonical[RR_CONTROL_NAME_LEN];
   g_snprintf(canonical, sizeof(canonical), "%s%u", prefix, (unsigned)serial);
   if (!*digits || *end || !serial || serial >= G_MAXINT || strcmp(canonical, id)) {
      goto done;
   }
   gboolean level = !strcmp(name, "TRUE");
   if (constant ? !rr_control_graph_source_add(rr_logic_model, id) :
                  !rr_control_graph_gate_add(rr_logic_model, id, kind, inputs)) {
      goto done;
   }
   if (constant && !rr_control_graph_source_set(rr_logic_model, id, true, level)) {
      goto done;
   }
   gate_view_t *b = &rr_logic_blocks[rr_logic_block_count++];
   *b = (gate_view_t){.kind = kind, .inputs = inputs, .constant = constant,
                     .level = level, .x = x, .y = y};
   g_strlcpy(b->id, id, sizeof(b->id));
   rr_logic_serial = MAX(rr_logic_serial, (unsigned)serial);
   if (!rr_pages_move(logic_pages, id, page)) {
      goto done;
   }
   for (gsize i = 0; i < g_variant_n_children(wires); i++) {
      const char *from, *to;
      guint pin;
      g_variant_get_child(wires, i, "(&s&su)", &from, &to, &pin);
      /* A block restore can only reconnect its own incident wires. */
      if ((strcmp(id, from) && strcmp(id, to)) || strlen(from) >= RR_CONTROL_NAME_LEN ||
          strlen(to) >= RR_CONTROL_NAME_LEN || pin >= 32 ||
          !rr_logic_connect(from, to, pin, FALSE)) {
         goto done;
      }
   }
   ok = TRUE;
done:
   g_variant_unref(wires);
   return ok;
}
static gboolean logic_delete_raw(const char *id) {
   gate_view_t *b = rr_logic_find(id);
   if (!logic_gate_block(b)) {
      return FALSE;
   }
   for (unsigned i = 0; i < rr_logic_wire_count;) {
      if (logic_wire_attached(&rr_logic_wires[i], id)) {
         if (!logic_wire_remove_raw(i)) {
            return FALSE;
         }
      } else {
         i++;
      }
   }
   if (!(b->constant ? rr_control_graph_source_remove(rr_logic_model, id) :
                       rr_control_graph_gate_remove(rr_logic_model, id))) {
      return FALSE;
   }
   unsigned index = (unsigned)(b - rr_logic_blocks);
   if (logic_pages && !rr_pages_move(logic_pages, id, 1)) {
      return FALSE;
   }
   memmove(&rr_logic_blocks[index], &rr_logic_blocks[index + 1],
           (rr_logic_block_count - index - 1) * sizeof(rr_logic_blocks[0]));
   rr_logic_block_count--;
   return TRUE;
}
static gboolean logic_edit_raw(unsigned op, GVariant *args, unsigned *reverse, GVariant **inverse) {
   const char *id, *name, *from, *to;
   guint pin, inputs;
   gboolean level;
   gate_view_t *b;
   rr_gate_kind_t kind;
   switch (op) {
      case LOGIC_CONNECT:
      case LOGIC_DISCONNECT:
         g_variant_get(args, "(&s&su)", &from, &to, &pin);
         if (strlen(from) >= RR_CONTROL_NAME_LEN || strlen(to) >= RR_CONTROL_NAME_LEN || pin >= 32) {
            return FALSE;
         }
         *reverse = op == LOGIC_CONNECT ? LOGIC_DISCONNECT : LOGIC_CONNECT;
         *inverse = g_variant_ref(args);
         if (op == LOGIC_CONNECT) {
            return rr_logic_connect(from, to, pin, FALSE);
         }
         for (unsigned i = 0; i < rr_logic_wire_count; i++) {
            if (!strcmp(rr_logic_wires[i].from, from) && !strcmp(rr_logic_wires[i].to, to) &&
                rr_logic_wires[i].pin == pin) {
               return logic_wire_remove_raw(i);
            }
         }
         return FALSE;
      case LOGIC_CREATE:
         g_variant_get_child(args, 0, "&s", &id);
         *reverse = LOGIC_DELETE;
         *inverse = g_variant_ref_sink(g_variant_new("(s)", id));
         return logic_create_raw(args);
      case LOGIC_DELETE:
         g_variant_get(args, "(&s)", &id);
         b = rr_logic_find(id);
         if (!logic_gate_block(b)) {
            return FALSE;
         }
         *reverse = LOGIC_CREATE;
         *inverse = g_variant_ref_sink(logic_block_spec(b, TRUE));
         return logic_delete_raw(id);
      case LOGIC_CONFIGURE:
         g_variant_get(args, "(&s&su)", &id, &name, &inputs);
         b = rr_logic_find(id);
         if (!logic_gate_block(b) || b->constant || !rr_gate_kind_parse(name, &kind)) {
            return FALSE;
         }
         *reverse = LOGIC_CONFIGURE;
         *inverse = g_variant_ref_sink(g_variant_new("(ssu)", id, rr_gate_kind_name(b->kind), b->inputs));
         if (!rr_control_graph_gate_configure(rr_logic_model, id, kind, inputs)) {
            return FALSE;
         }
         b->kind = kind;
         b->inputs = inputs;
         return TRUE;
      case LOGIC_CONSTANT:
         g_variant_get(args, "(&sb)", &id, &level);
         b = rr_logic_find(id);
         if (!logic_gate_block(b) || !b->constant) {
            return FALSE;
         }
         *reverse = LOGIC_CONSTANT;
         *inverse = g_variant_ref_sink(g_variant_new("(sb)", id, b->level));
         if (!rr_control_graph_source_set(rr_logic_model, id, true, level)) {
            return FALSE;
         }
         b->level = level;
         return TRUE;
      default:
         return FALSE;
   }
}
static gboolean logic_edit_apply(GVariant *args, char **inverse_id, GVariant **inverse_args, GError **error, void *user) {
   if (!logic_edit_owned() || !rr_logic_model ||
       !g_strcmp0(g_getenv("RRCLIENT_GTK_THREAD_EXPERIMENT"), "1")) {
      return FALSE;
   }
   char *current = logic_serialize();
   gboolean committed = current && !g_strcmp0(current, logic_committed_snapshot);
   g_free(current);
   if (!committed) {
      return FALSE;
   }
   rr_control_graph_t *fresh = rr_control_graph_copy(rr_logic_model);
   char *page_text = logic_pages ? rr_pages_export(logic_pages) : NULL;
   rr_pages_t *new_pages = page_text ? rr_pages_import(page_text) : NULL;
   g_free(page_text);
   if (!fresh || !new_pages) {
      rr_control_graph_free(fresh);
      rr_pages_free(new_pages);
      return FALSE;
   }
   gate_view_t *old_blocks = g_memdup2(rr_logic_blocks, sizeof(rr_logic_blocks));
   wire_view_t *old_wires = g_memdup2(rr_logic_wires, sizeof(rr_logic_wires));
   unsigned old_count = rr_logic_block_count, old_wire_count = rr_logic_wire_count, old_serial = rr_logic_serial;
   rr_control_graph_t *old_graph = rr_logic_model;
   rr_pages_t *old_pages = logic_pages;
   rr_logic_model = fresh;
   logic_pages = new_pages;
   unsigned reverse = 0;
   GVariant *inverse = NULL;
   gboolean ok = logic_edit_raw(GPOINTER_TO_UINT(user), args, &reverse, &inverse);
   char *serialized = ok ? logic_serialize() : NULL;
   ok = serialized && rrclient_database_setting_set(LOGIC_STORE, serialized);
   if (ok) {
      rr_control_graph_free(old_graph);
      rr_pages_free(old_pages);
      g_free(logic_committed_snapshot);
      logic_committed_snapshot = serialized;
      *inverse_id = g_strdup(logic_edit_ids[reverse]);
      *inverse_args = inverse;
   } else {
      rr_control_graph_free(fresh);
      rr_pages_free(new_pages);
      rr_logic_model = old_graph;
      logic_pages = old_pages;
      memcpy(rr_logic_blocks, old_blocks, sizeof(rr_logic_blocks));
      memcpy(rr_logic_wires, old_wires, sizeof(rr_logic_wires));
      rr_logic_block_count = old_count;
      rr_logic_wire_count = old_wire_count;
      rr_logic_serial = old_serial;
      g_free(serialized);
      g_clear_pointer(&inverse, g_variant_unref);
      g_set_error_literal(error, g_quark_from_static_string("rrclient-action"), 2,
                          "Control edit rejected: invalid topology, properties or persistence failure");
   }
   g_free(old_blocks);
   g_free(old_wires);
   return ok;
}

rrui_actions_t *rr_logic_actions(void) {
   /* The action registry is core-owned. GTK interacts through copied
    * requests/replies; never hand its mutable pointer across threads. */
   if (logic_actions) {
      return g_thread_self() == logic_actions_owner ? logic_actions : NULL;
   }
   rr_logic_model_init();
   if (!rr_logic_model) {
      return NULL;
   }
   logic_actions_owner = g_thread_self();
   logic_actions = rrui_actions_new(128);
   const rrui_action_desc_t layout = {
      .id = LOGIC_LAYOUT_ACTION, .description = "Set positions and note sizes of existing control blocks",
      .signature = LOGIC_LAYOUT_SIGNATURE, .flags = RRUI_ACTION_RECORD | RRUI_ACTION_REVERSIBLE,
      .apply = logic_layout_apply
   };
   if (!rrui_actions_register(logic_actions, &layout, NULL)) {
      g_clear_pointer(&logic_actions, rrui_actions_free);
      return NULL;
   }
   static const char *const signatures[] = {"(ssu)", "(ssu)", "(ssuddua(ssu))", "(s)", "(ssu)", "(sb)"};
   static const char *const descriptions[] = {
      "Connect control wire", "Disconnect control wire", "Create gate or constant with stable ID",
      "Delete gate or constant and its incident wires", "Configure gate type and input count", "Set constant value"
   };
   for (unsigned i = 0; i < G_N_ELEMENTS(logic_edit_ids); i++) {
      rrui_action_desc_t desc = {.id = logic_edit_ids[i], .description = descriptions[i],
         .signature = signatures[i], .flags = RRUI_ACTION_RECORD | RRUI_ACTION_REVERSIBLE,
         .apply = logic_edit_apply, .user = GUINT_TO_POINTER(i)};
      if (!rrui_actions_register(logic_actions, &desc, NULL)) {
         g_clear_pointer(&logic_actions, rrui_actions_free);
         return NULL;
      }
   }
   return logic_actions;
}

/* The recorder's state and generated script belong to the core action
 * registry. Replies are immutable JSON on the GTK event domain. */
static void logic_macro_notify(rrui_actions_t *actions) {
   dict *reply = dict_new();
   if (reply) {
      dict_add(reply, "operation", "status");
      dict_add_bool(reply, "ok", actions != NULL);
      dict_add_bool(reply, "available", actions != NULL);
      dict_add_int(reply, "state", actions ? rrui_actions_record_state(actions) : RRUI_RECORD_IDLE);
      event_emit_dict("client.logic.macro.reply", NULL, reply);
      dict_free(reply);
   }
}
static void logic_macro_command(const char *event, const char *payload, rrconn_t *conn, void *user) {
   (void)event;
   (void)conn;
   (void)user;
   const char *op = payload ? payload : "status";
   rrui_actions_t *actions = rr_logic_actions();
   GError *error = NULL;
   char *source = NULL;
   gboolean ok = actions != NULL;
   if (ok && !strcmp(op, "start")) {
      ok = rrui_actions_record_start(actions, &error);
   } else if (ok && !strcmp(op, "pause")) {
      ok = rrui_actions_record_pause(actions, TRUE, &error);
   } else if (ok && !strcmp(op, "resume")) {
      ok = rrui_actions_record_pause(actions, FALSE, &error);
   } else if (ok && !strcmp(op, "stop")) {
      source = rrui_actions_record_stop(actions, &error);
      ok = source != NULL;
   } else if (strcmp(op, "status")) {
      ok = FALSE;
   }
   dict *reply = dict_new();
   if (reply) {
      dict_add(reply, "operation", op);
      dict_add_bool(reply, "ok", ok);
      dict_add_bool(reply, "available", actions != NULL);
      dict_add_int(reply, "state", actions ? rrui_actions_record_state(actions) : RRUI_RECORD_IDLE);
      if (source) {
         dict_add(reply, "source", source);
      }
      if (!ok) {
         dict_add(reply, "error", error ? error->message : "Macro action registry is unavailable on its owner thread");
      }
      event_emit_dict("client.logic.macro.reply", NULL, reply);
      dict_free(reply);
   }
   g_clear_error(&error);
   g_free(source);
}

static void logic_macro_observe(const char *event, const char *payload, rrconn_t *conn, void *user) {
   (void)conn;
   (void)user;
   rrui_actions_t *actions = logic_actions;
   if (!actions || g_thread_self() != logic_actions_owner) {
      return;
   }
   if (!strcmp(event, "client.logic.macro.invalidate")) {
      rrui_actions_invalidate_history(actions);
      logic_macro_notify(actions);
      return;
   }
   dict *d = payload ? json2dict(payload) : NULL;
   GError *error = NULL;
   GVariant *forward = d ? g_variant_parse(G_VARIANT_TYPE(LOGIC_LAYOUT_SIGNATURE),
                                          dict_get(d, "forward", ""), NULL, NULL, &error) : NULL;
   g_clear_error(&error);
   GVariant *inverse = d ? g_variant_parse(G_VARIANT_TYPE(LOGIC_LAYOUT_SIGNATURE),
                                          dict_get(d, "inverse", ""), NULL, NULL, &error) : NULL;
   g_clear_error(&error);
   if (!forward || !inverse || !rrui_actions_observe(actions, LOGIC_LAYOUT_ACTION, forward,
                                                     LOGIC_LAYOUT_ACTION, inverse, NULL)) {
      rrui_actions_invalidate_history(actions);
   }
   g_clear_pointer(&forward, g_variant_unref);
   g_clear_pointer(&inverse, g_variant_unref);
   dict_free(d);
   logic_macro_notify(actions);
}

void rr_logic_macro_register_events(void) {
   /* Register on the core domain, but initialize the model lazily after
    * client settings and storage are available. */
   event_on_domain_token("client.logic.macro.command", logic_macro_command, NULL, "core");
   event_on_domain_token("client.logic.macro.observe", logic_macro_observe, NULL, "core");
   event_on_domain_token("client.logic.macro.invalidate", logic_macro_observe, NULL, "core");
}

/* Extract a geometry-only delta from the committed control graph. Both
 * keyfiles came from logic_serialize(), not arbitrary external input. */
static gboolean logic_layout_delta(const char *before, const char *after, GVariant **forward, GVariant **inverse) {
   if (!before || !after) {
      return FALSE;
   }
   GKeyFile *a = g_key_file_new(), *b = g_key_file_new();
   GVariantBuilder old_rows, new_rows;
   g_variant_builder_init(&old_rows, G_VARIANT_TYPE("a(sdddd)"));
   g_variant_builder_init(&new_rows, G_VARIANT_TYPE("a(sdddd)"));
   gboolean ok = g_key_file_load_from_data(a, before, -1, G_KEY_FILE_NONE, NULL) &&
                 g_key_file_load_from_data(b, after, -1, G_KEY_FILE_NONE, NULL);
   int count = ok ? g_key_file_get_integer(a, "control", "gates", NULL) : -1;
   ok = ok && count >= 0 && count <= MAX_UI_GATES &&
        count == g_key_file_get_integer(b, "control", "gates", NULL);
   unsigned changed = 0;
   for (int i = 0; ok && i < count; i++) {
      char group[32];
      g_snprintf(group, sizeof(group), "gate.%d", i);
      char *id = g_key_file_get_string(a, group, "id", NULL);
      char *next_id = g_key_file_get_string(b, group, "id", NULL);
      gate_view_t *block = rr_logic_find(id);
      gboolean note = block && block->note;
      double x = g_key_file_get_double(a, group, "x", NULL);
      double y = g_key_file_get_double(a, group, "y", NULL);
      double nx = g_key_file_get_double(b, group, "x", NULL);
      double ny = g_key_file_get_double(b, group, "y", NULL);
      double w = note ? g_key_file_get_double(a, group, "width", NULL) : 0.;
      double h = note ? g_key_file_get_double(a, group, "height", NULL) : 0.;
      double nw = note ? g_key_file_get_double(b, group, "width", NULL) : 0.;
      double nh = note ? g_key_file_get_double(b, group, "height", NULL) : 0.;
      ok = id && !g_strcmp0(id, next_id) && logic_geometry_valid(block, x, y, w, h) &&
           logic_geometry_valid(block, nx, ny, nw, nh);
      if (ok && (x != nx || y != ny || w != nw || h != nh)) {
         g_variant_builder_add(&old_rows, "(sdddd)", id, x, y, w, h);
         g_variant_builder_add(&new_rows, "(sdddd)", id, nx, ny, nw, nh);
         changed++;
      }
      const char *keys[] = {"x", "y", "width", "height"};
      for (unsigned k = 0; k < (note ? 4u : 2u); k++) {
         g_key_file_remove_key(a, group, keys[k], NULL);
         g_key_file_remove_key(b, group, keys[k], NULL);
      }
      g_free(id);
      g_free(next_id);
   }
   if (ok) {
      char *remaining_a = g_key_file_to_data(a, NULL, NULL);
      char *remaining_b = g_key_file_to_data(b, NULL, NULL);
      ok = changed && !g_strcmp0(remaining_a, remaining_b);
      g_free(remaining_a);
      g_free(remaining_b);
   }
   if (ok) {
      *forward = g_variant_ref_sink(g_variant_new("(a(sdddd))", &new_rows));
      *inverse = g_variant_ref_sink(g_variant_new("(a(sdddd))", &old_rows));
   } else {
      g_variant_builder_clear(&new_rows);
      g_variant_builder_clear(&old_rows);
   }
   g_key_file_unref(a);
   g_key_file_unref(b);
   return ok;
}

void rr_logic_save(void) {
   gchar *value = logic_serialize();
   if (value) {
      gboolean saved = rrclient_database_setting_set(LOGIC_STORE, value);
      if (logic_actions && g_strcmp0(logic_committed_snapshot, value)) {
         GVariant *forward = NULL, *inverse = NULL;
         gboolean layout = saved && logic_layout_delta(logic_committed_snapshot, value, &forward, &inverse);
         if (g_thread_self() == logic_actions_owner) {
            if (!layout || !rrui_actions_observe(logic_actions, LOGIC_LAYOUT_ACTION, forward,
                                                 LOGIC_LAYOUT_ACTION, inverse, NULL)) {
               rrui_actions_invalidate_history(logic_actions);
            }
         } else if (layout) {
            dict *d = dict_new();
            char *f = g_variant_print(forward, TRUE);
            char *i = g_variant_print(inverse, TRUE);
            if (d && f && i) {
               dict_add(d, "forward", f);
               dict_add(d, "inverse", i);
               event_emit_dict("client.logic.macro.observe", NULL, d);
            } else {
               event_emit("client.logic.macro.invalidate", NULL, NULL);
            }
            dict_free(d);
            g_free(f);
            g_free(i);
         } else {
            event_emit("client.logic.macro.invalidate", NULL, NULL);
         }
         g_clear_pointer(&forward, g_variant_unref);
         g_clear_pointer(&inverse, g_variant_unref);
      }
      g_free(logic_committed_snapshot);
      logic_committed_snapshot = value;
   }
}
gboolean rr_logic_connect(const char *src, const char *dst, unsigned pin, gboolean save) {
   if (!src || !dst) {
      return FALSE;
   }
   if (save && logic_edit_owned()) {
      return logic_edit_invoke(LOGIC_CONNECT, g_variant_new("(ssu)", src, dst, pin));
   }
   char parent_id[RR_CONTROL_NAME_LEN];
   logic_pin_parent(src, parent_id);
   gate_view_t *target = rr_logic_find(dst), *source = rr_logic_find(parent_id);
   if (!rr_logic_model || !src || !target || (logic_pages && !rr_pages_wire_allowed(logic_pages, parent_id, dst)) || target->constant || target->note ||
       (source && source->sign) || rr_logic_wire_count >= MAX_UI_WIRES) {
      return FALSE;
   }
   if (target->sign) {
      bool valid = false, high = false;
      if (pin || !rr_control_graph_output(rr_logic_model, src, &valid, &high)) {
         return FALSE;
      }
      for (unsigned i = 0; i < rr_logic_wire_count; i++) {
         if (!strcmp(rr_logic_wires[i].to, dst)) {
            return FALSE;
         }
      }
   } else if (!rr_control_graph_connect(rr_logic_model, src, dst, pin)) {
      return FALSE;
   }
   wire_view_t *w = &rr_logic_wires[rr_logic_wire_count++];
   g_strlcpy(w->from, src, sizeof(w->from));
   g_strlcpy(w->to, dst, sizeof(w->to));
   w->pin = pin;
   if (save) {
      rr_logic_save();
   }
   return TRUE;
}
static void restore_model(const gchar *saved) {
   if (!saved) {
      return;
   }
   GKeyFile *k = g_key_file_new();
   if (!g_key_file_load_from_data(k, saved, -1, G_KEY_FILE_NONE, NULL)) {
      goto done;
   }
   /* No implicit migration of old index-only wires: a stale PTT layout
    * must never be silently reconnected to a new named port. */
   if (g_key_file_get_integer(k, "control", "version", NULL) != 2) {
      goto done;
   }
   char *layout = g_key_file_get_string(k, "control", "page-layout", NULL);
   if (layout) {
      rr_pages_t *new_pages = rr_pages_import(layout);
      g_free(layout);
      if (!new_pages) {
         goto done;
      }
      rr_pages_free(logic_pages);
      logic_pages = new_pages;
   }
   int ng = CLAMP(g_key_file_get_integer(k, "control", "gates", NULL), 0, MAX_UI_GATES);
   int nw = CLAMP(g_key_file_get_integer(k, "control", "wires", NULL), 0, MAX_UI_WIRES);
   rr_logic_serial = MAX(0, g_key_file_get_integer(k, "control", "serial", NULL));
   for (int i = 0; i < ng; i++) {
      char group[40];
      g_snprintf(group, sizeof(group), "gate.%d", i);
      gchar *name = g_key_file_get_string(k, group, "id", NULL);
      gchar *kind = g_key_file_get_string(k, group, "kind", NULL);
      gchar *xs = g_key_file_get_string(k, group, "x", NULL);
      gchar *ys = g_key_file_get_string(k, group, "y", NULL);
      rr_gate_kind_t type = RR_GATE_AND;
      int inputs = g_key_file_get_integer(k, group, "inputs", NULL);
      double x = xs ? g_ascii_strtod(xs, NULL) : -1., y = ys ? g_ascii_strtod(ys, NULL) : -1.;
      gboolean sign = kind && !strcmp(kind, "SIGN");
      gboolean timer = kind && !strcmp(kind, "TIMER");
      gboolean constant = kind && (!strcmp(kind, "TRUE") || !strcmp(kind, "FALSE"));
      gboolean level = kind && !strcmp(kind, "TRUE");
      if (name &&
          (g_str_has_prefix(name, "gate.") || g_str_has_prefix(name, "constant.") || g_str_has_prefix(name, "sign.") || g_str_has_prefix(name, "timer.")) &&
          kind && (sign || constant || timer || rr_gate_kind_parse(kind, &type)) && isfinite(x) && isfinite(y) && x >= 0 && x <= 100000 && y >= 0 &&
          y <= 100000 &&
          (sign || ((constant || timer) ? rr_control_graph_source_add(rr_logic_model, name)
                                        : rr_control_graph_gate_add(rr_logic_model, name, type, (unsigned)inputs)))) {
         gate_view_t *b = &rr_logic_blocks[rr_logic_block_count++];
         g_strlcpy(b->id, name, sizeof(b->id));
         b->kind = constant ? RR_GATE_AND : type;
         b->inputs = constant ? 0u : (unsigned)inputs;
         b->constant = constant || timer;
         b->level = level;
         b->x = x;
         b->y = y;
         b->sign = sign;
         b->timer = timer;
         if (timer) {
            b->timer_mode = (guint)g_key_file_get_integer(k, group, "timer_mode", NULL);
            if (b->timer_mode >= 4 && b->timer_mode <= 6) {
               logic_solar_sources(name, true);
            }
            if (b->timer_mode >= 4 && b->timer_mode <= 6) {
               logic_solar_sources(name, true);
            }
            b->timer_solar_dawn = g_key_file_get_boolean(k, group, "timer_solar_dawn", NULL);
            b->timer_on_event = g_key_file_has_key(k, group, "timer_on_event", NULL) ? (guint)g_key_file_get_integer(k, group, "timer_on_event", NULL) : 0u;
            b->timer_off_event = g_key_file_has_key(k, group, "timer_off_event", NULL) ? (guint)g_key_file_get_integer(k, group, "timer_off_event", NULL) : 1u;
            b->timer_on_offset_seconds = g_key_file_has_key(k, group, "timer_on_offset_seconds", NULL)
                                            ? g_key_file_get_integer(k, group, "timer_on_offset_seconds", NULL)
                                            : b->timer_offset_seconds;
            b->timer_off_offset_seconds =
               g_key_file_has_key(k, group, "timer_off_offset_seconds", NULL) ? g_key_file_get_integer(k, group, "timer_off_offset_seconds", NULL) : 0;
            if (b->timer_on_event > 3) {
               b->timer_on_event = 0;
            }
            if (b->timer_off_event > 3) {
               b->timer_off_event = 1;
            }
            b->timer_ms = (guint)g_key_file_get_integer(k, group, "timer_ms", NULL);
            b->timer_seconds_of_day = (guint)g_key_file_get_integer(k, group, "timer_seconds_of_day", NULL);
            b->timer_location_set = g_key_file_get_boolean(k, group, "timer_location_set", NULL);
            b->timer_latitude = g_key_file_get_double(k, group, "timer_latitude", NULL);
            b->timer_longitude = g_key_file_get_double(k, group, "timer_longitude", NULL);
            b->timer_offset_seconds = g_key_file_get_integer(k, group, "timer_offset_seconds", NULL);
         }
         b->note = sign && g_key_file_get_boolean(k, group, "note", NULL);
         if (b->note) {
            double w = g_key_file_has_key(k, group, "width", NULL) ? g_key_file_get_double(k, group, "width", NULL) : 220.;
            double h = g_key_file_has_key(k, group, "height", NULL) ? g_key_file_get_double(k, group, "height", NULL) : 160.;
            b->width = isfinite(w) ? CLAMP(w, 120., 1200.) : 220.;
            b->height = isfinite(h) ? CLAMP(h, 90., 900.) : 160.;
         }
         if (sign) {
            char *label = g_key_file_get_string(k, group, "label", NULL);
            g_strlcpy(b->label, label ? label : "ON AIR", sizeof(b->label));
            g_free(label);
            char *off_label = g_key_file_get_string(k, group, "off_label", NULL);
            g_strlcpy(b->off_label, off_label ? off_label : "", sizeof(b->off_label));
            g_free(off_label);
            b->color = (uint32_t)g_key_file_get_integer(k, group, "color", NULL);
            b->on_fg = g_key_file_has_key(k, group, "on_fg", NULL) ? (uint32_t)g_key_file_get_integer(k, group, "on_fg", NULL) : 0xffffff;
            b->off_fg = g_key_file_has_key(k, group, "off_fg", NULL) ? (uint32_t)g_key_file_get_integer(k, group, "off_fg", NULL) : 0x606060;
            b->off_bg = g_key_file_has_key(k, group, "off_bg", NULL) ? (uint32_t)g_key_file_get_integer(k, group, "off_bg", NULL) : 0x181818;
            b->border = !g_key_file_has_key(k, group, "border", NULL) || g_key_file_get_boolean(k, group, "border", NULL);
            char *font = g_key_file_get_string(k, group, "font", NULL);
            g_strlcpy(b->font, font ? font : "Sans Bold 12", sizeof(b->font));
            g_free(font);
         }
         if (constant || timer) {
            rr_control_graph_source_set(rr_logic_model, name, true, constant && level);
         }
         /* Timer sources are armed only after the full graph has passed
          * validation and its replacement transaction has committed. */
      }
      g_free(name);
      g_free(kind);
      g_free(xs);
      g_free(ys);
   }
   for (int i = 0; i < nw; i++) {
      char group[40];
      g_snprintf(group, sizeof(group), "wire.%d", i);
      gchar *from = g_key_file_get_string(k, group, "from", NULL);
      gchar *to = g_key_file_get_string(k, group, "to", NULL);
      gchar *from_port = g_key_file_get_string(k, group, "from_port", NULL);
      gchar *to_port = g_key_file_get_string(k, group, "to_port", NULL);
      bool out = false, in = false;
      unsigned src_index = 0, dst_index = 0;
      if (from && to && rr_control_graph_port_index(from_port, &out, &src_index) && out && src_index == 0 &&
          rr_control_graph_port_index(to_port, &in, &dst_index) && !in) {
         if (!g_str_has_prefix(from, "gate.") && !g_str_has_prefix(from, "constant.") && !g_str_has_prefix(from, "timer.") &&
             !g_str_has_prefix(from, "sign.")) {
            rr_control_graph_source_add(rr_logic_model, from);
         }
         rr_logic_connect(from, to, dst_index, FALSE);
      }
      g_free(from_port);
      g_free(to_port);
      g_free(from);
      g_free(to);
   }
done:
   g_key_file_unref(k);
}
static void logic_timers_arm_persistent(void) {
   for (unsigned i = 0; i < rr_logic_block_count; i++) {
      gate_view_t *b = &rr_logic_blocks[i];
      if (b->timer && b->timer_mode >= 2) {
         rr_logic_timer_start(b->id);
      }
   }
}
static void register_baseline_sources(rr_control_graph_t *graph) {
   for (unsigned i = 0; i < RR_SERCOM_VRIG_MAX; i++) {
      char id[64];
      g_snprintf(id, sizeof(id), "vrig%u", i);
      rr_control_graph_source_add(graph, id);
      rr_control_graph_source_set(graph, id, true, false);
   }
   rr_control_graph_source_add(graph, RRCLIENT_ROUTING_PTT_LOCAL);
   rr_control_graph_source_set(graph, RRCLIENT_ROUTING_PTT_LOCAL, true, false);
   for (unsigned i = 1; i <= RR_LOCAL_MODEM_MAX; i++) {
      char id[64];
      g_snprintf(id, sizeof(id), "modem%u.ptt", i);
      rr_control_graph_source_add(graph, id);
      rr_control_graph_source_set(graph, id, true, false);
   }
   /* Speech detector COS is a boolean output of the utility block, not
    * another visual block. Register stable IDs before saved wires reload. */
   for (unsigned i = 1; i <= RR_AUDIO_UTILITY_MAX; i++) {
      char id[64];
      g_snprintf(id, sizeof(id), "proc.utility.%u", i);
      rr_control_graph_source_add(graph, id);
      rr_control_graph_source_set(graph, id, false, false);
   }
}

/* Import the historical GTK-only indicator once. Keep its PTT display
 * geometry, but retire the legacy sign only after saving the shared node. */
static void migrate_legacy_onair(void) {
   char *saved = rrclient_database_setting_get("audio.graph.onair");
   if (!saved || !*saved) {
      g_free(saved);
      return;
   }
   double x, y, px, py, scale;
   int visible, bound, ptt = 1;
   int n = sscanf(saved, "%lf,%lf,%lf,%lf,%lf,%d,%d,%d", &x, &y, &px, &py, &scale, &visible, &bound, &ptt);
   if (n < 7 || !visible || !isfinite(x) || !isfinite(y) || x < 0 || y < 0 || x > 100000 || y > 100000) {
      g_free(saved);
      return;
   }
   char *source = rrclient_database_setting_get("audio.graph.onair.source");
   if (bound && source && *source) {
      bool valid = false, high = false;
      if (!rr_logic_output(source, &valid, &high)) {
         g_free(source);
         g_free(saved);
         return;
      }
      if (rr_logic_wire_count >= MAX_UI_WIRES) {
         g_free(source);
         g_free(saved);
         return;
      }
   }
   gate_view_t *sign = rr_logic_find("sign.legacy-onair");
   if (!sign) {
      sign = rr_logic_add_sign("ON AIR", 0x8c0f0a);
      if (!sign) {
         g_free(source);
         g_free(saved);
         return;
      }
      g_strlcpy(sign->id, "sign.legacy-onair", sizeof(sign->id));
      sign->x = x;
      sign->y = y;
      sign->on_fg = 0xff4a38;
      sign->off_fg = 0x807a80;
      sign->off_bg = 0x242b33;
      g_strlcpy(sign->font, "Sans Bold 31", sizeof(sign->font));
   }
   if (bound && source && *source) {
      bool connected = false;
      for (unsigned i = 0; i < rr_logic_wire_count; i++) {
         if (!strcmp(rr_logic_wires[i].to, sign->id)) {
            connected = true;
            break;
         }
      }
      if (!connected && !rr_logic_connect(source, sign->id, 0, FALSE)) {
         rr_logic_remove(sign->id);
         g_free(source);
         g_free(saved);
         return;
      }
   }
   rr_logic_save();
   char *legacy = g_strdup_printf("%.2f,%.2f,%.2f,%.2f,%.2f,0,0,%d", x, y, px, py, scale, ptt);
   rrclient_database_setting_set("audio.graph.onair", legacy);
   rrclient_database_setting_set("audio.graph.onair.source", "");
   g_free(legacy);
   g_free(source);
   g_free(saved);
}

void rr_logic_model_init(void) {
   if (rr_logic_model) {
      return;
   }
   rr_logic_model = rr_control_graph_new();
   if (!rr_logic_model) {
      return;
   }
   if (!logic_pages) {
      logic_pages = rr_pages_new();
   }
   register_baseline_sources(rr_logic_model);
   gchar *saved = rrclient_database_setting_get(LOGIC_STORE);
   if (saved && rr_control_graph_text_validate(saved, NULL)) {
      restore_model(saved);
      logic_timers_arm_persistent();
   }
   g_free(saved);
   migrate_legacy_onair();
   /* A new graph has a real empty baseline even before the first edit is
    * persisted. Invalid old settings are not undo candidates. */
   g_free(logic_committed_snapshot);
   logic_committed_snapshot = logic_serialize();
}
gboolean rr_logic_output(const char *name, bool *valid, bool *high) {
   return rr_logic_model && rr_control_graph_output(rr_logic_model, name, valid, high);
}
void rr_logic_signal(const char *name, bool valid, bool high) {
   if (rr_logic_model) {
      rr_control_graph_source_set(rr_logic_model, name, valid, high);
   }
}
void rr_logic_reset_sources(void) {
   if (!rr_logic_model) {
      return;
   }
   for (unsigned i = 1; i <= RR_AUDIO_UTILITY_MAX; i++) {
      char id[64];
      g_snprintf(id, sizeof(id), "proc.utility.%u", i);
      rr_control_graph_source_set(rr_logic_model, id, false, false);
   }
   for (unsigned i = 0; i < RR_SERCOM_VRIG_MAX; i++) {
      char id[64];
      g_snprintf(id, sizeof(id), "vrig%u", i);
      rr_control_graph_source_set(rr_logic_model, id, false, false);
   }
   rr_control_graph_source_set(rr_logic_model, RRCLIENT_ROUTING_PTT_LOCAL, false, false);
   for (unsigned i = 1; i <= RR_LOCAL_MODEM_MAX; i++) {
      char id[64];
      g_snprintf(id, sizeof(id), "modem%u.ptt", i);
      rr_control_graph_source_set(rr_logic_model, id, false, false);
   }
}

gboolean rr_logic_remove(const char *id) {
   gate_view_t *b = rr_logic_find(id);
   if (!b) {
      return FALSE;
   }
   if (logic_edit_owned() && logic_gate_block(b)) {
      return logic_edit_invoke(LOGIC_DELETE, g_variant_new("(s)", id));
   }
   if (b->timer) {
      logic_timer_cancel_sources(b);
   }
   /* Disconnect both normal and pulse outputs before unregistering them.
    * The graph and its persisted wire list must not diverge. */
   for (unsigned i = 0; i < rr_logic_wire_count;) {
      char source_parent[RR_CONTROL_NAME_LEN];
      logic_pin_parent(rr_logic_wires[i].from, source_parent);
      if (!strcmp(source_parent, id) || !strcmp(rr_logic_wires[i].to, id)) {
         if (!rr_logic_disconnect_index(i)) {
            return FALSE;
         }
      } else {
         i++;
      }
   }
   if (b->timer && b->timer_mode >= 4 && b->timer_mode <= 6) {
      logic_solar_sources(id, false);
   }
   if (!b->sign && !(b->constant ? rr_control_graph_source_remove(rr_logic_model, id) : rr_control_graph_gate_remove(rr_logic_model, id))) {
      return FALSE;
   }
   unsigned index = (unsigned)(b - rr_logic_blocks);
   memmove(&rr_logic_blocks[index], &rr_logic_blocks[index + 1], (rr_logic_block_count - index - 1) * sizeof(rr_logic_blocks[0]));
   rr_logic_block_count--;
   if (logic_pages) {
      rr_pages_move(logic_pages, id, 1);
   }
   rr_logic_save();
   return TRUE;
}

gboolean rr_logic_disconnect_index(unsigned i) {
   if (i >= rr_logic_wire_count) {
      return FALSE;
   }
   if (logic_edit_owned()) {
      const wire_view_t *w = &rr_logic_wires[i];
      return logic_edit_invoke(LOGIC_DISCONNECT, g_variant_new("(ssu)", w->from, w->to, w->pin));
   }
   if (!logic_wire_remove_raw(i)) {
      return FALSE;
   }
   rr_logic_save();
   return TRUE;
}

gate_view_t *rr_logic_add(rr_gate_kind_t kind, unsigned inputs, bool constant, bool level) {
   rr_logic_model_init();
   if (!rr_logic_model || rr_logic_block_count >= MAX_UI_GATES) {
      return NULL;
   }
   char id[RR_CONTROL_NAME_LEN];
   if (logic_edit_owned()) {
      unsigned serial = rr_logic_serial;
      do {
         if (serial >= G_MAXINT - 1u) {
            return NULL;
         }
         g_snprintf(id, sizeof(id), "%s.%u", constant ? "constant" : "gate", ++serial);
      } while (rr_logic_find(id));
      gate_view_t spec = {.kind = kind, .inputs = constant ? 0u : inputs,
         .constant = constant, .level = level,
         .x = 100. + ((rr_logic_block_count + 1u) % 3u) * 240.,
         .y = 600. + ((rr_logic_block_count + 1u) / 3u) * 165.};
      g_strlcpy(spec.id, id, sizeof(spec.id));
      return logic_edit_invoke(LOGIC_CREATE, logic_block_spec(&spec, FALSE)) ? rr_logic_find(id) : NULL;
   }
   do {
      g_snprintf(id, sizeof(id), "%s.%u", constant ? "constant" : "gate", ++rr_logic_serial);
   } while (rr_logic_find(id));
   if (constant) {
      if (!rr_control_graph_source_add(rr_logic_model, id)) {
         return NULL;
      }
      rr_control_graph_source_set(rr_logic_model, id, true, level);
   } else if (!rr_control_graph_gate_add(rr_logic_model, id, kind, inputs)) {
      return NULL;
   }
   gate_view_t *b = &rr_logic_blocks[rr_logic_block_count++];
   *b = (gate_view_t){.kind = kind,
                      .inputs = constant ? 0 : inputs,
                      .constant = constant,
                      .level = level,
                      .x = 100. + (rr_logic_block_count % 3) * 240.,
                      .y = 600. + (rr_logic_block_count / 3) * 165.};
   g_strlcpy(b->id, id, sizeof(b->id));
   rr_logic_save();
   return b;
}
gboolean rr_logic_configure(const char *id, rr_gate_kind_t kind, unsigned inputs) {
   if (id && logic_edit_owned()) {
      return logic_edit_invoke(LOGIC_CONFIGURE, g_variant_new("(ssu)", id, rr_gate_kind_name(kind), inputs));
   }
   gate_view_t *b = rr_logic_find(id);
   if (!b || b->constant || b->sign || !rr_control_graph_gate_configure(rr_logic_model, id, kind, inputs)) {
      return FALSE;
   }
   b->kind = kind;
   b->inputs = inputs;
   rr_logic_save();
   return TRUE;
}
gboolean rr_logic_constant_set(const char *id, gboolean level) {
   if (id && logic_edit_owned()) {
      return logic_edit_invoke(LOGIC_CONSTANT, g_variant_new("(sb)", id, level));
   }
   gate_view_t *b = rr_logic_find(id);
   if (!logic_gate_block(b) || !b->constant || !rr_control_graph_source_set(rr_logic_model, id, true, level)) {
      return FALSE;
   }
   b->level = level;
   rr_logic_save();
   return TRUE;
}
static bool sign_properties_ok(const char *label, uint32_t color) {
   if (!label || !*label || strlen(label) >= 64 || !g_utf8_validate(label, -1, NULL) || color > 0xffffff) {
      return false;
   }
   for (const char *p = label; *p; p = g_utf8_next_char(p)) {
      if (g_unichar_iscntrl(g_utf8_get_char(p))) {
         return false;
      }
   }
   return true;
}
gate_view_t *rr_logic_add_sign(const char *label, uint32_t color) {
   rr_logic_model_init();
   if (!rr_logic_model || rr_logic_block_count >= MAX_UI_GATES || !sign_properties_ok(label, color)) {
      return NULL;
   }
   char id[RR_CONTROL_NAME_LEN];
   do {
      g_snprintf(id, sizeof(id), "sign.%u", ++rr_logic_serial);
   } while (rr_logic_find(id));
   gate_view_t *b = &rr_logic_blocks[rr_logic_block_count++];
   *b = (gate_view_t){.sign = TRUE,
                      .inputs = 1,
                      .color = color,
                      .on_fg = 0xffffff,
                      .off_fg = 0x606060,
                      .off_bg = 0x181818,
                      .font = "Sans Bold 12",
                      .border = TRUE,
                      .x = 100. + (rr_logic_block_count % 3) * 240.,
                      .y = 600. + (rr_logic_block_count / 3) * 165.};
   g_strlcpy(b->id, id, sizeof(b->id));
   g_strlcpy(b->label, label, sizeof(b->label));
   rr_logic_save();
   return b;
}
gate_view_t *rr_logic_add_note(const char *label) {
   gate_view_t *b = rr_logic_add_sign("Note", 0xffec99);
   if (!b) {
      return NULL;
   }
   b->note = TRUE;
   b->width = 220.;
   b->height = 160.;
   b->off_bg = 0xffec99;
   b->off_fg = 0x27211c;
   b->on_fg = 0x27211c;
   g_strlcpy(b->font, "Sans 11", sizeof(b->font));
   if (label && g_utf8_validate(label, -1, NULL) && strlen(label) < sizeof(b->label)) {
      g_strlcpy(b->label, label, sizeof(b->label));
   }
   rr_logic_save();
   return b;
}
gboolean rr_logic_note_set_text(const char *id, const char *text) {
   gate_view_t *b = rr_logic_find(id);
   if (!b || !b->note || !text || strlen(text) >= sizeof(b->label) || !g_utf8_validate(text, -1, NULL)) {
      return FALSE;
   }
   for (const char *p = text; *p; p = g_utf8_next_char(p)) {
      gunichar ch = g_utf8_get_char(p);
      if (g_unichar_iscntrl(ch) && ch != '\n' && ch != '\t') {
         return FALSE;
      }
   }
   g_strlcpy(b->label, text, sizeof(b->label));
   rr_logic_save();
   return TRUE;
}
gboolean rr_logic_note_resize(const char *id, double width, double height) {
   gate_view_t *b = rr_logic_find(id);
   if (!b || !b->note || !isfinite(width) || !isfinite(height)) {
      return FALSE;
   }
   b->width = CLAMP(width, 120., 1200.);
   b->height = CLAMP(height, 90., 900.);
   rr_logic_save();
   return TRUE;
}
gboolean rr_logic_sign_texts(const char *id, const char *on_text, const char *off_text) {
   gate_view_t *b = rr_logic_find(id);
   if (!b || !b->sign || b->note || !sign_properties_ok(on_text, b->color) ||
       !off_text || strlen(off_text) >= sizeof(b->off_label) || !g_utf8_validate(off_text, -1, NULL))
      return FALSE;
   for (const char *p = off_text; *p; p = g_utf8_next_char(p))
      if (g_unichar_iscntrl(g_utf8_get_char(p))) return FALSE;
   g_strlcpy(b->label, on_text, sizeof(b->label));
   g_strlcpy(b->off_label, off_text, sizeof(b->off_label));
   rr_logic_save();
   return TRUE;
}
gboolean rr_logic_sign_configure(const char *id, const char *label, uint32_t color) {
   gate_view_t *b = rr_logic_find(id);
   if (!b || !b->sign || !sign_properties_ok(label, color)) {
      return FALSE;
   }
   g_strlcpy(b->label, label, sizeof(b->label));
   b->color = color;
   rr_logic_save();
   return TRUE;
}
gboolean rr_logic_sign_style(const char *id, const char *label, uint32_t on_fg, uint32_t on_bg, uint32_t off_fg, uint32_t off_bg, const char *font,
                             gboolean border) {
   gate_view_t *b = rr_logic_find(id);
   if (!b || !b->sign || !sign_properties_ok(label, on_bg) || on_fg > 0xffffff || off_fg > 0xffffff || off_bg > 0xffffff || !font || !*font ||
       strlen(font) >= sizeof(b->font) || !g_utf8_validate(font, -1, NULL)) {
      return FALSE;
   }
   for (const char *p = font; *p; p = g_utf8_next_char(p)) {
      if (g_unichar_iscntrl(g_utf8_get_char(p))) {
         return FALSE;
      }
   }
   char name[sizeof(b->label)], font_copy[sizeof(b->font)];
   g_strlcpy(name, label, sizeof(name));
   g_strlcpy(font_copy, font, sizeof(font_copy));
   g_strlcpy(b->label, name, sizeof(b->label));
   g_strlcpy(b->font, font_copy, sizeof(b->font));
   b->color = on_bg;
   b->on_fg = on_fg;
   b->off_fg = off_fg;
   b->off_bg = off_bg;
   b->border = !!border;
   rr_logic_save();
   return TRUE;
}
gboolean rr_logic_sign_state(const char *id, bool *valid, bool *high) {
   if (!valid || !high) {
      return FALSE;
   }
   *valid = *high = false;
   gate_view_t *b = rr_logic_find(id);
   if (!b || !b->sign) {
      return FALSE;
   }
   for (unsigned i = 0; i < rr_logic_wire_count; i++) {
      if (!strcmp(rr_logic_wires[i].to, id)) {
         return rr_logic_output(rr_logic_wires[i].from, valid, high);
      }
   }
   return TRUE;
}

/* Pages are core routing metadata: never create invisible cross-page cables.
 * Existing page 1 works unchanged for configurations predating this feature. */
size_t rr_logic_page_count(void) {
   rr_logic_model_init();
   return rr_pages_count(logic_pages);
}
gboolean rr_logic_page_at(size_t index, rr_page_info_t *out) {
   rr_logic_model_init();
   return rr_pages_at(logic_pages, index, out);
}
uint32_t rr_logic_page_of(const char *node) {
   rr_logic_model_init();
   char parent[RR_CONTROL_NAME_LEN];
   logic_pin_parent(node, parent);
   return rr_pages_node(logic_pages, parent);
}
gboolean rr_logic_page_add(const char *name, const char *description, uint32_t *id) {
   rr_logic_model_init();
   uint32_t created = 0;
   if (!rr_pages_add(logic_pages, &created)) {
      return FALSE;
   }
   if (!rr_pages_update(logic_pages, created, name ? name : "", description ? description : "")) {
      rr_pages_remove(logic_pages, created);
      return FALSE;
   }
   if (id) {
      *id = created;
   }
   rr_logic_save();
   return TRUE;
}
gboolean rr_logic_page_update(uint32_t id, const char *name, const char *description) {
   rr_logic_model_init();
   if (!rr_pages_update(logic_pages, id, name ? name : "", description ? description : "")) {
      return FALSE;
   }
   rr_logic_save();
   return TRUE;
}
/* Validate a full multiselection against a temporary page map.
 * Moving two wired gates together is legal, unlike moving them one-by-one
 * (which would reject the first move as a transient cross-page cable). */
gboolean rr_logic_page_move_many(const char *const *nodes, size_t count, uint32_t page) {
   rr_logic_model_init();
   if (!nodes || !count || !logic_pages) {
      return FALSE;
   }
   char *serialized = rr_pages_export(logic_pages);
   if (!serialized) {
      return FALSE;
   }
   rr_pages_t *candidate = rr_pages_import(serialized);
   g_free(serialized);
   if (!candidate) {
      return FALSE;
   }
   gboolean ok = TRUE;
   for (size_t i = 0; i < count; i++) {
      if (!nodes[i] || !rr_logic_find(nodes[i]) || !rr_pages_move(candidate, nodes[i], page)) {
         ok = FALSE;
         break;
      }
   }
   for (unsigned i = 0; ok && i < rr_logic_wire_count; i++) {
      char parent[RR_CONTROL_NAME_LEN];
      logic_pin_parent(rr_logic_wires[i].from, parent);
      if (!rr_pages_wire_allowed(candidate, parent, rr_logic_wires[i].to)) {
         ok = FALSE;
      }
   }
   if (ok) {
      rr_pages_t *old = logic_pages;
      logic_pages = candidate;
      candidate = old;
      rr_logic_save();
   }
   rr_pages_free(candidate);
   return ok;
}
gboolean rr_logic_page_move(const char *node, uint32_t page) {
   return rr_logic_page_move_many(&node, 1, page);
}
gboolean rr_logic_page_remove(uint32_t id) {
   rr_logic_model_init();
   /* Never silently migrate live controls to Page 1. The page must
    * already be empty; destructive removals require explicit confirmation
    * at the editor and are performed before this metadata operation. */
   if (!rr_pages_page_empty(logic_pages, id)) return FALSE;
   char *data = rr_pages_export(logic_pages);
   if (!data) {
      return FALSE;
   }
   rr_pages_t *candidate = rr_pages_import(data);
   g_free(data);
   if (!candidate || !rr_pages_remove(candidate, id)) {
      rr_pages_free(candidate);
      return FALSE;
   }
   for (unsigned i = 0; i < rr_logic_wire_count; i++) {
      char parent[RR_CONTROL_NAME_LEN];
      logic_pin_parent(rr_logic_wires[i].from, parent);
      if (!rr_pages_wire_allowed(candidate, parent, rr_logic_wires[i].to)) {
         rr_pages_free(candidate);
         return FALSE;
      }
   }
   rr_pages_free(logic_pages);
   logic_pages = candidate;
   rr_logic_save();
   return TRUE;
}

gchar *rr_logic_export(void) {
   /* The last completed edit, not an in-progress drag or stale DB value. */
   rr_logic_model_init();
   return g_strdup(logic_committed_snapshot);
}
gboolean rr_logic_import(const char *serialized) {
   /* Import validates the complete topology first, then stages a separate
    * evaluator. Failed restoration returns to the old graph and positions. */
   if (!rr_logic_model || !rr_control_graph_text_validate(serialized, NULL)) {
      return FALSE;
   }
   GKeyFile *meta = g_key_file_new();
   if (!g_key_file_load_from_data(meta, serialized, -1, G_KEY_FILE_NONE, NULL)) {
      g_key_file_unref(meta);
      return FALSE;
   }
   unsigned expected_blocks = (unsigned)g_key_file_get_integer(meta, "control", "gates", NULL);
   unsigned expected_wires = (unsigned)g_key_file_get_integer(meta, "control", "wires", NULL);
   g_key_file_unref(meta);
   rr_control_graph_t *fresh = rr_control_graph_new();
   gate_view_t *old_blocks = g_memdup2(rr_logic_blocks, sizeof(rr_logic_blocks));
   wire_view_t *old_wires = g_memdup2(rr_logic_wires, sizeof(rr_logic_wires));
   if (!fresh || !old_blocks || !old_wires) {
      rr_control_graph_free(fresh);
      g_free(old_blocks);
      g_free(old_wires);
      return FALSE;
   }
   rr_control_graph_t *old = rr_logic_model;
   rr_pages_t *old_pages = logic_pages;
   logic_pages = rr_pages_new();
   unsigned previous_blocks = rr_logic_block_count, previous_wires = rr_logic_wire_count, previous_serial = rr_logic_serial;
   rr_logic_model = fresh;
   memset(rr_logic_blocks, 0, sizeof(rr_logic_blocks));
   memset(rr_logic_wires, 0, sizeof(rr_logic_wires));
   rr_logic_block_count = rr_logic_wire_count = rr_logic_serial = 0;
   register_baseline_sources(rr_logic_model);
   restore_model(serialized);
   gboolean ok = rr_logic_block_count == expected_blocks && rr_logic_wire_count == expected_wires;
   if (ok) {
      for (unsigned i = 0; i < previous_blocks; i++) {
         if (old_blocks[i].timer) {
            logic_timer_cancel_sources(&old_blocks[i]);
         }
      }
      rr_control_graph_free(old);
      rr_pages_free(old_pages);
      logic_timers_arm_persistent();
      rrclient_database_setting_set(LOGIC_STORE, serialized);
      g_free(logic_committed_snapshot);
      logic_committed_snapshot = logic_serialize();
      if (logic_actions && g_thread_self() == logic_actions_owner) {
         rrui_actions_invalidate_history(logic_actions);
      }
   } else {
      rr_control_graph_free(rr_logic_model);
      rr_logic_model = old;
      rr_pages_free(logic_pages);
      logic_pages = old_pages;
      memcpy(rr_logic_blocks, old_blocks, sizeof(rr_logic_blocks));
      memcpy(rr_logic_wires, old_wires, sizeof(rr_logic_wires));
      rr_logic_block_count = previous_blocks;
      rr_logic_wire_count = previous_wires;
      rr_logic_serial = previous_serial;
   }
   g_free(old_blocks);
   g_free(old_wires);
   return ok;
}
